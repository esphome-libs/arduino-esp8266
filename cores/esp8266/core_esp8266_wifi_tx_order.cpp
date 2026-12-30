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
 * fix_sdk_libs.sh renames these calls in wDev_ProcessFiq() (wdev.o) to the
 * functions below. They keep the older queue active until its end is handled,
 * then call the library's own functions.
 */

#include <cstddef>
#include <c_types.h>

extern "C"
{
    // Part of the library's transmit state, see TxState
    extern uint32_t lmacConfMib[];

    void lmacProcessAckTimeout();
    void lmacProcessTXStartData(uint32_t queue);
    void lmacProcessCtsTimeout(uint32_t queue);
    void lmacProcessTxRtsError(uint32_t error, uint32_t queue);

}  // extern "C"

// The library's interrupt handler, which calls the functions below, keeps the interrupt status here.
// Not in the namespace below: the compiler would take a variable that nothing writes for zero.
register uint32_t interrupt_status asm("a12");

namespace
{

// Higher queue numbers mean "none" in active_queue, and "the active queue" as an argument
constexpr uint32_t TX_QUEUE_COUNT = 8;

enum class TxQueueState : uint8_t
{
    TX_QUEUE_STATE_WAITING = 1,  // for its turn, or for the answer to its RTS
    TX_QUEUE_STATE_SENDING = 2,
};

// The library's own data, the same in every version that a build can use. Only the queue states, the active queue and
// the frame on air are used here; the other fields put them at the right place.
struct TxQueue
{
    uint8_t      library_data_before_state[17];
    TxQueueState state;
    uint8_t      library_data_after_state[18];
};
struct TxState
{
    uint8_t  active_queue;
    uint32_t statistics[8];  // lmacConfMib, the only part with a public name
    void*    waiting_frame;
    void*    frame_on_air;
    uint8_t  clear_type;
    alignas(4) TxQueue queues[TX_QUEUE_COUNT];
};
static_assert(offsetof(TxState, statistics) == 4);
static_assert(offsetof(TxState, frame_on_air) == 0x28);
static_assert(offsetof(TxState, queues) == 0x30);
static_assert(sizeof(TxQueue) == 36);

inline __attribute__((always_inline)) TxState* tx_state()
{
    return reinterpret_cast<TxState*>(lmacConfMib - 1);
}

inline __attribute__((always_inline)) bool is_frame_end_pending()
{
    return (interrupt_status & (1 << 19)) != 0;
}

// Returns the active queue if the pending frame end belongs to it, else new_queue.
inline __attribute__((always_inline)) uint32_t get_queue_to_finish(uint32_t new_queue)
{
    const TxState* tx           = tx_state();
    const uint32_t active_queue = tx->active_queue;
    if (!is_frame_end_pending() || active_queue >= TX_QUEUE_COUNT)
        return new_queue;
    const TxQueueState unfinished_state = tx->frame_on_air != nullptr
                                              ? TxQueueState::TX_QUEUE_STATE_SENDING
                                              : TxQueueState::TX_QUEUE_STATE_WAITING;
    return tx->queues[active_queue].state == unfinished_state ? active_queue : new_queue;
}

// The library blames new_queue for a failed RTS. Returns the queue it really belongs to and makes that one active.
uint32_t IRAM_ATTR __attribute__((noinline)) activate_failed_rts_queue(uint32_t new_queue)
{
    if (new_queue >= TX_QUEUE_COUNT)
        return new_queue;
    TxState* tx           = tx_state();
    uint32_t failed_queue = get_queue_to_finish(new_queue);
    if (failed_queue != new_queue && tx->frame_on_air != nullptr)
    {
        // The older queue was past its RTS, so new_queue did fail, and that overwrote the result of the older frame.
        // Handle the older frame as not acknowledged, so that it is sent again.
        lmacProcessAckTimeout();
        failed_queue = new_queue;
    }
    if (tx->queues[failed_queue].state == TxQueueState::TX_QUEUE_STATE_WAITING)
        tx->active_queue = failed_queue;
    return failed_queue;
}

}  // namespace

extern "C"
{
    // An RTS was sent. The library's own version always makes new_queue active.
    void IRAM_ATTR core_lmacProcessRtsStart(uint32_t new_queue)
    {
        tx_state()->active_queue = get_queue_to_finish(new_queue);
    }

    // A frame is being sent. If an older queue got no answer to its RTS, handle that first.
    void IRAM_ATTR core_lmacProcessTXStartData(uint32_t new_queue)
    {
        const uint32_t failed_queue = activate_failed_rts_queue(new_queue);
        if (failed_queue != new_queue)
            lmacProcessCtsTimeout(failed_queue);
        lmacProcessTXStartData(new_queue);
    }

    // An RTS got no answer.
    void IRAM_ATTR core_lmacProcessCtsTimeout(uint32_t new_queue)
    {
        lmacProcessCtsTimeout(activate_failed_rts_queue(new_queue));
    }

    // An RTS could not be sent.
    void IRAM_ATTR core_lmacProcessTxRtsError(uint32_t error, uint32_t new_queue)
    {
        lmacProcessTxRtsError(error, activate_failed_rts_queue(new_queue));
    }

}  // extern "C"
