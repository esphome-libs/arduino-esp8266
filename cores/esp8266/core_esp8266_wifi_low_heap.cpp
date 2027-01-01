/*
 * Two functions of the closed Wi-Fi library (libnet80211.a) that use memory from
 * the heap without checking that they got it, so the board crashed when the heap
 * was used up.
 *
 * fix_sdk_libs.sh makes the library call the core_ functions below instead of its
 * own functions of the same name.
 *
 * Not covered: frames received by the board's own access point, and the management
 * frames the library sends.
 */

#include <cstddef>

#include "Arduino.h"
#include "ets_sys.h"
#include "glue.h"
#include "user_interface.h"

#if defined(NONOSDK22x_190703) || defined(NONOSDK22x_191122) || defined(NONOSDK22x_191105)         \
    || defined(NONOSDK22x_191024) || defined(NONOSDK22x_190313) || defined(NONOSDK221)             \
    || defined(NONOSDK305)

extern "C"
{
    // The library's Wi-Fi state
    extern uint8_t g_ic[];

    // The pbuf of the library, which is the one of lwIP 1.4: the header of lwIP 2 does not fit
    struct LibraryPbuf
    {
        LibraryPbuf* next;
        void*        payload;
        uint16_t     tot_len;
        uint16_t     len;
        uint8_t      type;
        uint8_t      flags;
        uint16_t     ref;
        void*        frame;
    };
    static_assert(offsetof(LibraryPbuf, frame) == 16);

    // A received frame, as far as it is used here
    struct LibraryDescriptor
    {
        uint32_t unused;
        void*    buffer;
    };
    struct LibraryFrame
    {
        LibraryPbuf*       pbuf;
        LibraryDescriptor* descriptor;
        uint8_t            unused[14];
        uint16_t           length;
    };
    static_assert(offsetof(LibraryFrame, length) == 22);

    LibraryPbuf* library_pbuf_alloc(int layer, uint16_t length, int type) asm("pbuf_alloc");

    // Gives a received frame back to the library
    void ppRecycleRxPkt(LibraryFrame* frame);

    void core_ieee80211_phy_init(uint32_t phy_mode);
    void core_ieee80211_deliver_data(const uint8_t** interface, LibraryFrame* frame);
}

// The library's tables in flash have 16 bytes per rate, of which only this one is used. The first 4 are the 802.11b
// rates.
static constexpr uint32_t RATE_COUNT_11B = 4;
static const uint8_t      RATES[12] PROGMEM
    = { 0x8B, 0x96, 0x82, 0x84, 0x0C, 0x18, 0x30, 0x60, 0x6C, 0x12, 0x24, 0x48 };

// Runs for every beacon of the access point. The library copied a table of 212 bytes to the heap to read 5 or 13 bytes
// of it, and crashed without a free block for the copy.
void core_ieee80211_phy_init(uint32_t phy_mode)
{
    const bool     only_11b   = phy_mode == PHY_MODE_11B;
    const uint32_t rate_count = only_11b ? RATE_COUNT_11B : sizeof(RATES);

    g_ic[0x1FC] = 0;
    g_ic[0x1FD] = rate_count - 1;
    g_ic[0x2C]  = rate_count;
    g_ic[0x7C]  = only_11b ? 3 : 12;
    g_ic[0x7D]  = 0;
    g_ic[0x7E]  = 0;
    g_ic[0x7F]  = 4;
    memcpy_P(&g_ic[0x2D], RATES, rate_count);  // last, so nothing has to be kept over the call
}

static constexpr uint32_t INTERFACE_FLAGS_OFFSET = 57;
static constexpr int      LIBRARY_PBUF_RAW       = 3;
static constexpr int      LIBRARY_PBUF_REF       = 2;
static constexpr uint8_t  STATION_INPUT_TASK     = 28;

// Hands a received frame to lwIP. The library did not check that it got the 20 bytes for the pbuf. Without them the
// frame is now dropped the way the library drops one while the link is down.
void core_ieee80211_deliver_data(const uint8_t** interface, LibraryFrame* frame)
{
    if ((*interface)[INTERFACE_FLAGS_OFFSET] & GLUE_NETIF_FLAG_LINK_UP)
    {
        LibraryPbuf* pbuf = library_pbuf_alloc(LIBRARY_PBUF_RAW, frame->length, LIBRARY_PBUF_REF);
        if (pbuf != nullptr)
        {
            pbuf->payload = frame->descriptor->buffer;
            pbuf->frame   = frame;
            frame->pbuf   = pbuf;
            ets_post(STATION_INPUT_TASK, 0, reinterpret_cast<ETSParam>(pbuf));
            return;
        }
    }
    ppRecycleRxPkt(frame);
}

#else
#error "A new SDK has been added. Check this file against its libnet80211.a."
#endif
