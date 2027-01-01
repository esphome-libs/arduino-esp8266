/*
 * Three functions of the closed Wi-Fi library (libnet80211.a and libpp.a) that
 * use memory from the heap without checking that they got it, so the board
 * crashed when the heap was used up.
 *
 * fix_sdk_libs.sh makes the library call the core_ functions below instead of its
 * own functions of the same name.
 *
 * Not covered: frames received by the board's own access point, and its beacon.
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
    // The library's Wi-Fi state, as far as it is used here. Aligned, so bytes can be written as words.
    struct alignas(4) LibraryWifiState
    {
        uint8_t unused_0[44];
        uint8_t rate_count;
        uint8_t rates[15];  // the rates the board supports
        uint8_t unused_60[64];
        uint8_t data_rate;  // PHY_RATE_ codes
        uint8_t management_rate;
        uint8_t unknown_126;  // no reader found
        uint8_t unknown_127;  // no reader found
        uint8_t unused_128[380];
        uint8_t first_rate;  // the part of rates to send, also set by wifi_set_user_sup_rate()
        uint8_t last_rate;
    };
    static_assert(offsetof(LibraryWifiState, rate_count) == 0x2C);
    static_assert(offsetof(LibraryWifiState, data_rate) == 0x7C);
    static_assert(offsetof(LibraryWifiState, first_rate) == 0x1FC);
    extern LibraryWifiState g_ic;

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

    void* esf_buf_alloc(void* pbuf, uint32_t type, uint32_t length);
    void* core_esf_buf_alloc(void* pbuf, uint32_t type, uint32_t length);
}

// A rate as 802.11 frames carry it: in steps of 0.5 Mbit/s, marked when every device has to support it
static constexpr uint8_t rate(float mbit)
{
    return mbit * 2;
}
static constexpr uint8_t basic_rate(float mbit)
{
    return 0x80 | rate(mbit);
}

// The codes that FIXED_RATE in user_interface.h leaves out
static constexpr uint8_t PHY_RATE_1  = 0;
static constexpr uint8_t PHY_RATE_11 = 3;

// Runs at the start, when the Wi-Fi mode is set and, except in NONOSDK221, for beacons of the access point. The library
// copied a table of 212 bytes to the heap to read 5 or 13 bytes of it, and crashed without a free block for the copy.
void core_ieee80211_phy_init(uint32_t phy_mode)
{
    const bool    only_11b  = phy_mode == PHY_MODE_11B;
    const uint8_t last_rate = only_11b ? RATE_11B2M : RATE_11G36M;

    // In the order of support_rate in user_interface.h. All are written for 802.11b too, which only uses the first 4.
    uint8_t* rates = g_ic.rates;
    *rates++       = basic_rate(5.5f);
    *rates++       = basic_rate(11);
    *rates++       = basic_rate(1);
    *rates++       = basic_rate(2);
    *rates++       = rate(6);
    *rates++       = rate(12);
    *rates++       = rate(24);
    *rates++       = rate(48);
    *rates++       = rate(54);
    *rates++       = rate(9);
    *rates++       = rate(18);
    *rates++       = rate(36);

    g_ic.first_rate      = RATE_11B5M;
    g_ic.last_rate       = last_rate;
    g_ic.rate_count      = last_rate + 1;
    g_ic.data_rate       = only_11b ? PHY_RATE_11 : static_cast<uint8_t>(PHY_RATE_54);
    g_ic.management_rate = PHY_RATE_1;
    g_ic.unknown_126     = 0;
    g_ic.unknown_127     = 4;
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

// The library's codes for frames that take memory from the heap. Smaller ones have their own code and a fixed pool.
static constexpr uint32_t FRAME_TYPE_65_TO_256_BYTES = 4;
static constexpr uint32_t FRAME_TYPE_OVER_256_BYTES  = 6;

// Gets a management frame to send. The library takes four blocks from the heap for it but only checks the first one.
// Check that all four fit and return no frame otherwise, which the callers handle. Only the beacon of the board's own
// access point still crashes without its frame. Not used with NONOSDK305, which checks all four itself.
void* core_esf_buf_alloc(void* pbuf, uint32_t type, uint32_t length)
{
    if (type == FRAME_TYPE_65_TO_256_BYTES || type == FRAME_TYPE_OVER_256_BYTES)
    {
        // Same sizes and order as in the library, so its own allocations right after this fit too
        const size_t     sizes[]     = { 40, 12, 32, length };
        constexpr size_t block_count = sizeof(sizes) / sizeof(sizes[0]);
        void*            blocks[block_count];
        bool             all_fit = true;
        for (size_t i = 0; i < block_count; i++)
        {
            blocks[i] = pvPortMalloc(sizes[i], nullptr, 0);
            all_fit   = all_fit && blocks[i] != nullptr;
        }
        for (void* block : blocks)
            vPortFree(block, nullptr, 0);
        if (!all_fit)
            return nullptr;
    }
    return esf_buf_alloc(pbuf, type, length);
}

#else
#error "A new SDK has been added. Check this file against its libnet80211.a and libpp.a."
#endif
