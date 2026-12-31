/*
 * Fixes for mixed up and lost transmit interrupts of the closed Wi-Fi library (libpp.a).
 *
 * The library has several transmit queues but sends one frame at a time. It
 * remembers which queue is sending: the active queue. Before some frames it
 * sends a short request (RTS) and waits for the answer (CTS).
 *
 * When the interrupt is late, the end of one frame and the start of the next
 * arrive together. The library handles the start first, so the new queue
 * becomes active and is given the end of the older frame. After that the older
 * queue never sends again, or the library stops in an endless loop until the
 * watchdog resets the board.
 *
 * fix_sdk_libs.sh makes wDev_ProcessFiq() (wdev.o) call the core_ functions
 * below instead of the library functions of the same name. They keep the older
 * queue active until its end is handled, then do the library's work.
 *
 * A long interrupt lock, as for sending infrared, can also hide the end of a
 * frame completely. Then its queue waits forever, or, if the library still sees
 * the frame as on air, nothing is sent any more. No interrupt reports this, so
 * repair_stuck_wifi_queue() looks for it.
 */

#include <cstddef>
#include <c_types.h>

#include "Arduino.h"
#include "coredecls.h"
#include "esp8266_peri.h"
#include "interrupts.h"
#include "user_interface.h"

#if defined(NONOSDK22x_190703) || defined(NONOSDK22x_191122) || defined(NONOSDK22x_191105)         \
    || defined(NONOSDK22x_191024) || defined(NONOSDK22x_190313) || defined(NONOSDK221)             \
    || defined(NONOSDK305)

extern "C"
{
    void lmacProcessAckTimeout();
    void lmacProcessTxSuccess(uint32_t queue, uint32_t rssi);
    void lmacProcessTXStartData(uint32_t queue);
    void lmacProcessCtsTimeout(uint32_t queue);
    void lmacProcessTxRtsError(uint32_t error, uint32_t queue);
    // Stops in an endless loop if the queue is not idle
    void lmacTxFrame(void* frame, uint32_t queue);

}  // extern "C"

// The library's interrupt handler keeps the interrupt status here. Only valid in the core_ functions and their helpers.
register uint32_t interrupt_status asm("a12");

static constexpr uint32_t TX_QUEUE_COUNT = 8;

enum class TxQueueState : uint8_t
{
    TX_QUEUE_STATE_IDLE    = 0,
    TX_QUEUE_STATE_WAITING = 1,  // for its turn, or for the answer to its RTS
    TX_QUEUE_STATE_ON_AIR  = 2,
};

// The library's own data. The library_data fields are not used here, they only put the others at the right place.
struct TxQueue
{
    void*        frame;        // null while it is on air, see TxState
    uint8_t      radio_queue;  // the number of this queue in the radio
    uint8_t      library_data_before_state[12];
    TxQueueState state;
    uint8_t      library_data_after_state[18];
};
struct TxState
{
    uint8_t active_queue;  // TX_QUEUE_COUNT or higher: none
    uint8_t library_data_before_frame[39];
    void*   frame_on_air;
    uint8_t library_data_after_frame[4];
    TxQueue queues[TX_QUEUE_COUNT];
};
static_assert(offsetof(TxQueue, state) == 17);
static_assert(offsetof(TxState, frame_on_air) == 0x28);
static_assert(offsetof(TxState, queues) == 0x30);
static_assert(sizeof(TxQueue) == 36);

// The library's transmit state has no public name of its own, only the field at offset 4 has
extern TxState tx_state asm("lmacConfMib-4");

// The queue whose RTS has no result yet, TX_QUEUE_COUNT: none
static uint8_t open_rts_queue = TX_QUEUE_COUNT;

// The queue whose data start was handled together with its end, TX_QUEUE_COUNT: none
static uint8_t early_started_queue = TX_QUEUE_COUNT;

static constexpr uint32_t INTERRUPT_DATA_START = 1 << 18;
static constexpr uint32_t INTERRUPT_TX_END     = 1 << 19;

static inline __attribute__((always_inline)) bool is_end_pending()
{
    return (interrupt_status & INTERRUPT_TX_END) != 0;
}

static inline __attribute__((always_inline)) bool is_data_start_pending()
{
    return (interrupt_status & INTERRUPT_DATA_START) != 0;
}

#if defined(NONOSDK221) || defined(NONOSDK305)
static constexpr uint32_t get_ended_queue()
{
    return TX_QUEUE_COUNT;  // unknown: the handler of these SDKs keeps no transmit status
}
#else
// The handler keeps the transmit status here, bits 8 to 11 are the queue whose end came last
register uint32_t transmit_status asm("a15");

static inline __attribute__((always_inline)) uint32_t get_ended_queue()
{
    return (transmit_status >> 8) & 0xF;
}
#endif

// Returns the older queue that must be finished first, else new_queue: the queue of the frame on air, or the one whose RTS
// the pending end belongs to. Only one frame can be on air, so without a pending end the end of that frame was lost.
static uint32_t IRAM_ATTR get_queue_to_finish(uint32_t new_queue)
{
    if (tx_state.frame_on_air != nullptr)
        return tx_state.active_queue;
    if (is_end_pending() && open_rts_queue < TX_QUEUE_COUNT
        && tx_state.queues[open_rts_queue].state == TxQueueState::TX_QUEUE_STATE_WAITING)
        return open_rts_queue;
    return new_queue;
}

// Called when new_queue has the result of its RTS. Returns the older queue if the result of its RTS is still open, else
// new_queue. Makes the returned queue active if it is waiting. If an older frame was on air, ends that first.
static uint32_t IRAM_ATTR activate_queue_to_finish(uint32_t new_queue)
{
    uint32_t queue = new_queue;
    // The library passes a higher number to mean the active queue
    if (new_queue < TX_QUEUE_COUNT)
    {
        queue = get_queue_to_finish(new_queue);
        if (queue != new_queue && tx_state.frame_on_air != nullptr)
        {
            // The result of the older frame was overwritten by the new event or lost.
            // Handle that frame as not acknowledged, so that it is sent again.
            lmacProcessAckTimeout();
            queue = new_queue;
        }
        // Also needed without a pending end: completes the switch that the RTS start put off
        if (tx_state.queues[queue].state == TxQueueState::TX_QUEUE_STATE_WAITING)
            tx_state.active_queue = queue;
    }
    // If this was the result of the older RTS, the one of new_queue is still to come
    open_rts_queue = queue == new_queue ? TX_QUEUE_COUNT : new_queue;
    return queue;
}

// Called before the end of a frame is handled. If a whole newer frame came and went before this interrupt, the end is
// that of the newer frame: ends the older one as not acknowledged and handles the start of the newer one.
static void IRAM_ATTR activate_ended_queue()
{
    const uint32_t queue = get_ended_queue();
    if (tx_state.frame_on_air == nullptr || queue == tx_state.active_queue
        || queue >= TX_QUEUE_COUNT || !is_data_start_pending()
        || tx_state.queues[queue].state != TxQueueState::TX_QUEUE_STATE_WAITING)
        return;
    lmacProcessAckTimeout();
    lmacProcessTXStartData(queue);
    early_started_queue = queue;
}

static constexpr uint32_t SENDING_QUEUE_COUNT = 4;  // the library never sends from the other ones
static constexpr uint32_t STUCK_CHECK_INTERVAL_MS = 50;
// Repairing a healthy queue can reset the board, and one looked stuck in up to 4 checks in a row in tests. So the same
// frame must look stuck in this many checks, for 2 s.
static constexpr uint8_t STUCK_CHECK_COUNT = 40;

// Each queue of the radio has a control register, 24 bytes below the one before; the top bit says it is on
static bool is_radio_queue_enabled(uint8_t radio_queue)
{
    return (ESP8266_DREG(0x20DC4 - 24 * radio_queue) & (1UL << 31)) != 0;
}

// Called after every loop(). Watches one queue at a time, and stays on it only while the same frame looks stuck.
extern "C" void repair_stuck_wifi_queue()
{
    static uint32_t last_check_ms;
    static void*    watched_frame;
    static uint8_t  watched_queue;
    static uint8_t  stuck_checks;

    const uint32_t now = millis();
    if (now - last_check_ms < STUCK_CHECK_INTERVAL_MS)
        return;
    last_check_ms = now;

    const uint32_t queue_index = watched_queue;
    TxQueue&       queue       = tx_state.queues[queue_index];
    // With Wi-Fi off, every radio queue is off, which says nothing about a stuck one
    const bool             is_wifi_on = wifi_get_opmode() != NULL_MODE;
    esp8266::InterruptLock lock;
    const bool             is_active = tx_state.active_queue == queue_index;
    void*                  frame     = is_active ? tx_state.frame_on_air : queue.frame;
    const TxQueueState     stuck_state
        = is_active ? TxQueueState::TX_QUEUE_STATE_ON_AIR : TxQueueState::TX_QUEUE_STATE_WAITING;
    const bool looks_stuck = is_wifi_on && frame != nullptr && queue.state == stuck_state
                             && !is_radio_queue_enabled(queue.radio_queue);
    if (looks_stuck && (stuck_checks == 0 || frame == watched_frame))
    {
        watched_frame = frame;
        if (++stuck_checks < STUCK_CHECK_COUNT)
            return;
        if (is_active)
        {
            // As if nobody had answered: the library sends the frame again, or gives it up.
            // Not the core_ version, which only works inside the interrupt handler.
            lmacProcessAckTimeout();
        }
        else
        {
            queue.state = TxQueueState::TX_QUEUE_STATE_IDLE;
            lmacTxFrame(frame, queue_index);
        }
    }
    stuck_checks = 0;
    if (++watched_queue == SENDING_QUEUE_COUNT)
        watched_queue = 0;
}

extern "C"
{
    // A frame was acknowledged.
    void IRAM_ATTR core_lmacProcessTxSuccess(uint32_t queue, uint32_t rssi)
    {
        activate_ended_queue();
        lmacProcessTxSuccess(queue, rssi);
    }

    // A frame was not acknowledged.
    void IRAM_ATTR core_lmacProcessAckTimeout()
    {
        activate_ended_queue();
        lmacProcessAckTimeout();
    }

    // An RTS was sent. The library's own version always makes new_queue active.
    void IRAM_ATTR core_lmacProcessRtsStart(uint32_t new_queue)
    {
        const uint32_t queue  = get_queue_to_finish(new_queue);
        tx_state.active_queue = queue;
        // With two open, the older one gets its result first. SDK 3.0.5 reports an RTS after its data, then none is open.
        if (queue != open_rts_queue
            && tx_state.queues[new_queue].state == TxQueueState::TX_QUEUE_STATE_WAITING)
            open_rts_queue = new_queue;
    }

    // A frame is being sent. If an older queue got no answer to its RTS, handle that first.
    void IRAM_ATTR core_lmacProcessTXStartData(uint32_t new_queue)
    {
        const bool is_handled = new_queue == early_started_queue;
        early_started_queue   = TX_QUEUE_COUNT;
        const uint32_t queue  = is_handled ? new_queue : activate_queue_to_finish(new_queue);
        open_rts_queue        = TX_QUEUE_COUNT;
        if (is_handled)
            return;
        if (queue != new_queue)
            lmacProcessCtsTimeout(queue);
        lmacProcessTXStartData(new_queue);
    }

    // An RTS got no answer.
    void IRAM_ATTR core_lmacProcessCtsTimeout(uint32_t new_queue)
    {
        lmacProcessCtsTimeout(activate_queue_to_finish(new_queue));
    }

    // An RTS could not be sent.
    void IRAM_ATTR core_lmacProcessTxRtsError(uint32_t error, uint32_t new_queue)
    {
        lmacProcessTxRtsError(error, activate_queue_to_finish(new_queue));
    }

}  // extern "C"

#else
#error "A new SDK has been added. Check this file against its libpp.a."
#endif
