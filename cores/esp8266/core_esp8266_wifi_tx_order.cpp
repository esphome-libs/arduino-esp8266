/*
 * Fix for the transmit interrupt of the closed Wi-Fi library (libpp.a).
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
 */

#include <cstddef>
#include <c_types.h>

#if defined(NONOSDK22x_190703) || defined(NONOSDK22x_191122) || defined(NONOSDK22x_191105)         \
    || defined(NONOSDK22x_191024) || defined(NONOSDK22x_190313) || defined(NONOSDK221)             \
    || defined(NONOSDK305)

extern "C"
{
    void lmacProcessAckTimeout();
    void lmacProcessTXStartData(uint32_t queue);
    void lmacProcessCtsTimeout(uint32_t queue);
    void lmacProcessTxRtsError(uint32_t error, uint32_t queue);

}  // extern "C"

// The library's interrupt handler, which calls the functions below, keeps the interrupt status here
register uint32_t interrupt_status asm("a12");

static constexpr uint32_t TX_QUEUE_COUNT = 8;

enum class TxQueueState : uint8_t
{
    TX_QUEUE_STATE_WAITING = 1,  // for its turn, or for the answer to its RTS
    TX_QUEUE_STATE_SENDING = 2,
};

// The library's own data. The library_data fields are not used here, they only put the others at the right place.
struct TxQueue
{
    uint8_t      library_data_before_state[17];
    TxQueueState state;
    uint8_t      library_data_after_state[18];
};
struct TxState
{
    uint8_t  active_queue;      // TX_QUEUE_COUNT or higher: none
    uint32_t statistics[8];     // lmacConfMib
    void*    next_burst_frame;  // the active queue may send several frames in a row
    void*    frame_on_air;
    uint8_t  library_data;
    alignas(4) TxQueue queues[TX_QUEUE_COUNT];
};
static_assert(offsetof(TxState, statistics) == 4);
static_assert(offsetof(TxState, frame_on_air) == 0x28);
static_assert(offsetof(TxState, queues) == 0x30);
static_assert(sizeof(TxQueue) == 36);

// The library's transmit state has no public name of its own, only its second field has
extern TxState tx_state asm("lmacConfMib-4");

static constexpr uint32_t INTERRUPT_TX_END = 1 << 19;

static inline __attribute__((always_inline)) bool is_end_pending()
{
    return (interrupt_status & INTERRUPT_TX_END) != 0;
}

// Returns the active queue if the pending end (of its frame or its RTS) belongs to it, else new_queue.
static uint32_t IRAM_ATTR get_queue_to_finish(uint32_t new_queue)
{
    const uint32_t active_queue = tx_state.active_queue;
    if (!is_end_pending() || active_queue >= TX_QUEUE_COUNT)
        return new_queue;
    TxQueueState unfinished_state = TxQueueState::TX_QUEUE_STATE_SENDING;
    if (tx_state.frame_on_air == nullptr)
    {
        // Between two frames of a burst the active queue has nothing to finish
        if (tx_state.next_burst_frame != nullptr)
            return new_queue;
        // Otherwise it can only be waiting for the answer to its RTS
        unfinished_state = TxQueueState::TX_QUEUE_STATE_WAITING;
    }
    return tx_state.queues[active_queue].state == unfinished_state ? active_queue : new_queue;
}

// The library takes every event for one of new_queue. Returns the queue it really belongs to and makes that one active.
static uint32_t IRAM_ATTR activate_queue_of_event(uint32_t new_queue)
{
    // The library passes a higher number to mean the active queue
    if (new_queue >= TX_QUEUE_COUNT)
        return new_queue;
    uint32_t queue = get_queue_to_finish(new_queue);
    if (queue != new_queue && tx_state.frame_on_air != nullptr)
    {
        // The older queue was sending its frame, so the event is about new_queue, but it overwrote the older result.
        // Handle the older frame as not acknowledged, so that it is sent again.
        lmacProcessAckTimeout();
        queue = new_queue;
    }
    // Also needed without a pending end: completes the switch that the RTS start put off
    if (tx_state.queues[queue].state == TxQueueState::TX_QUEUE_STATE_WAITING)
        tx_state.active_queue = queue;
    return queue;
}

extern "C"
{
    // An RTS was sent. The library's own version always makes new_queue active.
    void IRAM_ATTR core_lmacProcessRtsStart(uint32_t new_queue)
    {
        tx_state.active_queue = get_queue_to_finish(new_queue);
    }

    // A frame is being sent. If an older queue got no answer to its RTS, handle that first.
    void IRAM_ATTR core_lmacProcessTXStartData(uint32_t new_queue)
    {
        const uint32_t queue = activate_queue_of_event(new_queue);
        if (queue != new_queue)
            lmacProcessCtsTimeout(queue);
        lmacProcessTXStartData(new_queue);
    }

    // An RTS got no answer.
    void IRAM_ATTR core_lmacProcessCtsTimeout(uint32_t new_queue)
    {
        lmacProcessCtsTimeout(activate_queue_of_event(new_queue));
    }

    // An RTS could not be sent.
    void IRAM_ATTR core_lmacProcessTxRtsError(uint32_t error, uint32_t new_queue)
    {
        lmacProcessTxRtsError(error, activate_queue_of_event(new_queue));
    }

}  // extern "C"

#else
#error "A new SDK has been added. Check this file against its libpp.a."
#endif
