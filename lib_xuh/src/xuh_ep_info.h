#ifndef XUH_EP_INFO_H_
#define XUH_EP_INFO_H_

/* Client-owned until publication and again after the result is collected.
 * Keep the word offsets in sync with XUH_Manager_IoLoop.S. */
#define XUH_SLOT_IDLE     0
#define XUH_SLOT_ASYNC    1
#define XUH_SLOT_BLOCKING 2
#define XUH_SLOT_TIMED    3

/* dev_addr of a slot that uses the default device's address */
#define XUH_SLOT_DEFAULT_DEVICE 0x80

#define XUH_TICK 12500  /* 125 us at 100 MHz */
#ifndef XUH_HS_RESPONSE_TIMEOUT_TICKS
#define XUH_HS_RESPONSE_TIMEOUT_TICKS 500
#endif

/* Time kept free at high speed, besides the packet and the response timeout,
 * for the slot scan, packet overhead, handshake and return to the tick timer:
 * 7 us, with a scan of up to XUH_SCAN_FREE_SLOTS positions. Each further
 * position takes 14 instructions: 163 ns at the 85.7 MIPS that the manager
 * needs. */
#define XUH_HS_OVERHEAD_TICKS 700
#define XUH_SCAN_FREE_SLOTS   8
#define XUH_SCAN_SLOT_TICKS   17

#ifndef __ASSEMBLER__
typedef struct XUH_ep_info
{
    unsigned chan_array_ptr;       // 0 Address of this slot in xuh_epChans
    unsigned ep_xud_chanend;       // 1 Manager channel end
    unsigned ep_client_chanend;    // 2 Client channel end
    unsigned token;                // 3 SETUP, OUT or IN
    unsigned data_pid;             // 4
    unsigned buffer_addr;          // 5
    unsigned word_length;          // 6 Negative word count
    unsigned tail_length_bytes;    // 7 Tail bytes shifted left by 5
    unsigned ep_addr;              // 8
    unsigned iso_period;           // 9 Microframes per service interval, 0 for non-ISO
    unsigned iso_max_bytes;        // 10 ISO payload limit
    unsigned state;                // 11 XUH_SLOT_*, set and cleared by the client
    int result;                    // 12 Bytes, zero or transfer error
    unsigned tick;                 // 13 Target while timed, then completion tick
    unsigned is_in;                // 14 Direction of the channel slot
    unsigned offset;               // 15 Timed ISO start relative to SOF, in 10 ns units
    unsigned dev_addr;             // 16 Device address, or XUH_SLOT_DEFAULT_DEVICE
    unsigned poll_period;          // 17 Ticks between tries after a NAK (a power of two), or 0
} XUH_ep_info;
#endif

#endif
