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

/* At high speed, a control or bulk packet that the device refused (NAK, bad
 * CRC or a repeated packet) is tried again in the same microframe, but not
 * sooner than this time after it was refused: 10 us. A device is often ready
 * a few microseconds late, and a wait for the next microframe costs it
 * 125 us each time.
 *
 * The time is kept only in a microframe: each microframe starts with no
 * slot refused, and a slot that was refused near the end of a microframe is
 * tried again at the start of the next one. The host starts no control,
 * bulk or interrupt transaction in the last 32 us of a microframe (a timed
 * ISO packet can be later), but the transaction that is refused can start
 * just before that and be a long OUT packet, so about 20 us is the
 * shortest time between such a refusal and the next try. The default is less
 * than that. A try in the same microframe also needs the time for one more
 * transaction before those last 32 us. A time of 125 us or more gives one
 * try in each microframe. */
#ifndef XUH_HS_RETRY_TICKS
#define XUH_HS_RETRY_TICKS 1000
#endif
/* Gap after a split token before the token that follows it, from the time
 * that the port has no more data: 150 ns. With the instructions that follow,
 * the gap on the bus is between the 88 and the 192 bit times (183 and 400 ns)
 * that USB 2.0 gives a host. */
#ifndef XUH_HS_SPLIT_GAP_TICKS
#define XUH_HS_SPLIT_GAP_TICKS 15
#endif

/* A high-bandwidth ISO endpoint has up to three transactions in a
 * microframe. Gap after the data packet of an OUT transaction before the
 * token of the next one, from the time that the port has no more data:
 * 150 ns, as after a split token. */
#ifndef XUH_HS_ISO_GAP_TICKS
#define XUH_HS_ISO_GAP_TICKS 15
#endif

/* Time kept free for each transaction of an ISO interval after the first,
 * besides its data: the answer of the device, which can come as late as the
 * response timeout, and 2 us for the token and the gap before it. After the
 * data of an IN transaction the host needs about 1.1 us to send the next
 * token, at the 85.7 MIPS that the manager needs. */
#define XUH_HS_ISO_NEXT_TICKS (XUH_HS_RESPONSE_TIMEOUT_TICKS + 200)

/* In data_pid of an IN slot with split transactions. The expected PID then
 * never matches, which takes a received data packet off the path that sends
 * an ACK: the hub gets no handshake for the data of a complete-split. */
#define XUH_SPLIT_IN_PID_FLAG 0x100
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
    unsigned iso_max_bytes;        // 10 ISO payload limit of a service interval
    unsigned state;                // 11 XUH_SLOT_*, set and cleared by the client
    int result;                    // 12 Bytes, zero or transfer error
    unsigned tick;                 // 13 Target while timed, then completion tick
    unsigned is_in;                // 14 Direction of the channel slot
    unsigned offset;               // 15 Timed ISO start relative to SOF, in 10 ns units
    unsigned dev_addr;             // 16 Device address, or XUH_SLOT_DEFAULT_DEVICE
    unsigned poll_period;          // 17 Ticks between tries after a NAK (a power of two), or 0
    unsigned cancel;               // 18 Set by the client to make the scheduler end the transfer
    unsigned split_start;          // 19 Start-split token, or 0 for a slot with no split transactions
    unsigned split_complete;       // 20 Complete-split token
    unsigned split_state;          // 21 Not 0 from a start-split until its complete-split has a
                                   //    result. The scheduler owns it while a transfer is active
    unsigned split_partial;        // 22 Bytes that a complete-split gave with MDATA: the rest
                                   //    comes with the next one
    unsigned iso_txn_bytes;        // 23 ISO payload limit of one transaction
    unsigned iso_txns;             // 24 ISO transactions in a service interval: 1 to 3
    unsigned iso_left;             // 25 OUT: bytes of the interval after the transaction in
                                   //    progress. IN: words in the buffer before it
    unsigned iso_parts;            // 26 OUT: data PID of the last transaction of the interval.
                                   //    IN: bytes of the first transaction of the interval,
                                   //    and of the second one in bits 31:16
    unsigned iso_reserve;          // 27 Ticks that the transactions after the first need
} XUH_ep_info;
#endif

#endif
