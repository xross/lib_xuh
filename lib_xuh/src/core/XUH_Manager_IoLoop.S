/* Host I/O loop, for high-speed and full-speed devices.
 *
 * The bus speed (xuh_deviceSpeed) selects when start-of-frame packets are sent
 * and the times in the XUH_HS_ and XUH_FS_ definitions below. Everything else
 * is common to both.
 *
 * Each 125 us tick starts at an absolute deadline. After SOF, reset recovery
 * and the full-speed end-of-frame guard, XUH_Schedule selects a transaction.
 * XUH_HostScheduler.inc owns slot selection, retries and client notification.
 * The packet paths return after the handshake, timeout or ISO data packet.
 *
 * Endpoint structure (words), shared with the client in xuh_ep_info.h:
 *   0 address of this slot's ready flag in the channel array
 *   1 manager channel end
 *   2 client channel end
 *   3 token
 *   4 data PID: next PID to send (OUT), next PID expected (IN)
 *   5 buffer (IN: start; OUT: end of whole words)
 *   6 OUT: negative number of whole words
 *   7 OUT: tail bytes << 5
 *   8 endpoint number
 *   9 ISO service period in microframes (0 for other transfers)
 *  10 ISO maximum payload of a service interval in bytes
 *  11 client state (idle, asynchronous, blocking or timed)
 *  12 transfer result
 *  13 target tick while timed, then service tick
 *  14 IN slot flag
 *  15 timed ISO offset from the nominal SOF deadline
 *  16 device address (used by the client only, to make the token)
 *  17 service period of an interrupt slot in ticks, or 0
 *  18 cancel request: the scheduler ends the transfer when it next comes to the slot
 *  19 start-split token, or 0 for a slot with no split transactions
 *  20 complete-split token
 *  21 split state: not 0 from a start-split until its complete-split has a result
 *  22 bytes that a complete-split gave with MDATA
 *  23 ISO maximum payload of one transaction in bytes
 *  24 ISO transactions in a service interval (1 to 3)
 *  25 ISO OUT: bytes of the interval after the transaction in progress
 *     ISO IN: words in the buffer before the transaction in progress
 *  26 ISO OUT: data PID of the last transaction of the interval
 *     ISO IN: bytes of the first transaction, and of the second in bits 31:16
 *  27 ISO: ticks that the transactions after the first need (see the scan)
 *
 * At high speed a byte takes 16.7 ns, so the paths from the device's PID to its
 * first word, round the word loops and from the end of a data packet to the ACK
 * are the time-critical ones. tests/test_hs_load.py checks them with other
 * threads busy. */

#include <xs1.h>
#include "xuh_ep_info.h"

#define USB_PIDn_SOF                    0xa5
#define USB_PIDn_ACK                    0xd2
#define USB_PIDn_NAK                    0x5a
#define USB_PIDn_NYET                   0x96
#define USB_PIDn_STALL                  0x1e
#define USB_PIDn_DATA0                  0xc3
#define USB_PIDn_DATA1                  0x4b
#define USB_PIDn_DATA2                  0x87
#define USB_PIDn_MDATA                  0x0f
#define USB_PIDn_ERR                    0x3c
#define DATA_PID_TOGGLE                 0x88    /* DATA0 ^ DATA1 */

/* Transfer error codes sent to the client; must match xuh.h */
#define XFER_TIMEOUT                    (-2)
#define XFER_STALL                      (-3)
#define XFER_PROTOCOL                   (-4)
#define XFER_CRC                        (-5)
#define XFER_SIZE                       (-6)
#define XFER_MISSED                     (-10)
#define XFER_CANCELLED                  (-11)

/* Times in reference clock ticks (100 MHz) */

/* From the end of the host's packet to the PID of the device's answer. A
 * device answers within 192 bit times at high speed and 6.5 at full speed; the
 * PHY adds to both. */
#ifndef XUH_FS_RESPONSE_TIMEOUT_TICKS
#define XUH_FS_RESPONSE_TIMEOUT_TICKS   2000    /* 20 us */
#endif

/* Gap after a SOF before the next packet. At full speed the transmit port
 * empties well before the PHY has finished the packet. */
#ifndef XUH_HS_SOF_GAP_TICKS
#define XUH_HS_SOF_GAP_TICKS            20
#endif
#ifndef XUH_FS_SOF_GAP_TICKS
#define XUH_FS_SOF_GAP_TICKS            300
#endif

/* Added at full speed to the gap between an OUT or SETUP token and its data
 * packet, for the same reason. The device times out 16 to 18 bit times after
 * the token, so this must stay short. */
#ifndef XUH_FS_TOKEN_DATA_GAP_TICKS
#define XUH_FS_TOKEN_DATA_GAP_TICKS     80
#endif

/* Ticks after the bus reset in which only SOFs are sent */
#ifndef XUH_RESET_RECOVERY_TICKS
#define XUH_RESET_RECOVERY_TICKS        160     /* 20 ms */
#endif

/* The crc instructions shift data in behind the CRC, so the USB CRC16 (initial
 * value 0xffff) is computed from an equivalent initial value and followed by
 * 32 zero bits. A received packet with its CRC included then leaves
 * CRC_RESIDUE. */
#define CRC_POLY                        0xa001
#define CRC_INIT                        0xf335
#define CRC_RESIDUE                     0xb001

/* crc = CRC of crc and the word `data`; index = index + 1 */
#ifdef __XS2A__
#define CRC32_NEXT(crc, data, poly, index) \
    crc32       crc, data, poly ; \
    add         index, index, 1
#else
#define CRC32_NEXT(crc, data, poly, index) \
    crc32_inc   crc, data, poly, index, 1
#endif

/* Stack frame */
#define STACKWORDS                      24
#define SP_NEXT_TIME                    8       /* Of the next tick */
#define SP_FULL_SPEED                   9
#define SP_RESPONSE_TIMEOUT             10
#define SP_SOF_GAP                      11
#define SP_SCAN                         12      /* Position the next scan starts from */
#define SP_RECOVER                      13      /* Ticks of reset recovery left */
#define SP_CHANS                        14      /* Channel array */
#define SP_DEFERRED                     15      /* Retries and ISO slots already served */
#define SP_TIMED_EP                     16      /* Earliest timed ISO slot in this scan */
#define SP_TIMED_OFFSET                 17
#define SP_TIMED_BIT                    18
#define SP_SLOT_BIT                     19      /* Of the slot in the transaction */
#define SP_SLEEPING                     20      /* Interrupt slots that wait for their tick */
#define SP_REFUSED                      21      /* Deferred slots to try again in this tick */
#define SP_RETRY_TIME                   22      /* When to try them again */

.globl XUH_IoLoop.nstackwords
.globl XUH_IoLoop.maxthreads
.globl XUH_IoLoop.maxtimers
.globl XUH_IoLoop.maxchanends
.linkset XUH_IoLoop.nstackwords, STACKWORDS
.linkset XUH_IoLoop.maxchanends, 0
.linkset XUH_IoLoop.maxtimers, 1
.linkset XUH_IoLoop.maxthreads, 0

/* Registers while running:
 *   r0 RXD port, r1 TXD port, r2 timer,
 *   r4 endpoint structure of the transaction in progress,
 *   r5 RxActive port during a transaction,
 *   r3 r6-r11 scratch; see the receive path for its use of them */

.globl XUH_IoLoop
.cc_top XUH_IoLoop.func, XUH_IoLoop
.text
.align 4
XUH_IoLoop:
    entsp       STACKWORDS
    stw         r4, sp[1]
    stw         r5, sp[2]
    stw         r6, sp[3]
    stw         r7, sp[4]
    stw         r8, sp[5]
    stw         r9, sp[6]
    stw         r10, sp[7]
    stw         r0, sp[SP_CHANS]
    clre

    ldw         r11, dp[xuh_deviceSpeed]    // 0: high speed
    stw         r11, sp[SP_FULL_SPEED]
    bt          r11, XUH_FullSpeedTimes
    ldc         r9, XUH_HS_RESPONSE_TIMEOUT_TICKS
    ldc         r10, XUH_HS_SOF_GAP_TICKS
    bu          XUH_StoreTimes
XUH_FullSpeedTimes:
    ldc         r9, XUH_FS_RESPONSE_TIMEOUT_TICKS
    ldc         r10, XUH_FS_SOF_GAP_TICKS
XUH_StoreTimes:
    stw         r9, sp[SP_RESPONSE_TIMEOUT]
    stw         r10, sp[SP_SOF_GAP]
    ldc         r11, 0
    stw         r11, sp[SP_SCAN]
    stw         r11, sp[SP_SLEEPING]
    stw         r11, sp[SP_REFUSED]
    ldc         r11, XUH_RESET_RECOVERY_TICKS
    stw         r11, sp[SP_RECOVER]

    /* RxActive low, on flag1, ends a received packet */
    ldw         r9, dp[flag1_port]
    setc        res[r9], XS1_SETC_COND_EQ
    setc        res[r9], XS1_SETC_IE_MODE_EVENT
    ldc         r11, 0
    setd        res[r9], r11

    /* One timer for the ticks and, during a transaction, the response */
    getr        r2, XS1_RES_TYPE_TIMER
    ecallf      r2
    gettime     r11
    ldc         r9, XUH_TICK
    add         r11, r11, r9
    stw         r11, sp[SP_NEXT_TIME]
    setd        res[r2], r11
    setc        res[r2], XS1_SETC_COND_AFTER

    ldw         r0, dp[p_usb_rxd]
    ldw         r1, dp[p_usb_txd]
    bu          XUH_WaitForTick

/* ------------------------------------------------------------------------ */
XUH_Tick:
    ldw         r6, sp[SP_NEXT_TIME]    // Schedule from this tick, not from now
    ldc         r9, XUH_TICK
    add         r6, r6, r9
    gettime     r7
    sub         r11, r6, r7
    ashr        r11, r11, 32
    bf          r11, XUH_TickOnTime
    add         r6, r7, r9              // Over a tick late (stopped by a debugger): do not catch up
XUH_TickOnTime:
    stw         r6, sp[SP_NEXT_TIME]
    setd        res[r2], r6

    ldw         r8, dp[sofCounter]      // r8: ticks: frame number << 3 | tick
    add         r9, r8, 1
    stw         r9, dp[sofCounter]
    ldw         r11, sp[SP_FULL_SPEED]
    bf          r11, XUH_Sof
    mov         r6, r8
    zext        r6, 3
    bf          r6, XUH_Sof
    eq          r7, r6, 7
    bt          r7, XUH_Idle            // End of full-speed frame guard
    bu          XUH_CheckRecovery

XUH_Sof:
    shr         r6, r8, 3
    ldc         r7, 0x7ff
    and         r6, r6, r7              // Frame number
    ldaw        r3, dp[crc5Table]
    ld8u        r3, r3[r6]
    shl         r3, r3, 16
    shl         r3, r3, 3               // CRC5 in bits 23:19
    shl         r6, r6, 8               // Frame number in bits 18:8
    or          r7, r6, r3
    ldc         r9, USB_PIDn_SOF
    or          r7, r7, r9
    outpw       res[r1], r7, 24
    syncr       res[r1]
    gettime     r3
    ldw         r11, sp[SP_SOF_GAP]
    add         r3, r3, r11
XUH_SofGap:
    gettime     r11
    sub         r11, r11, r3
    ashr        r11, r11, 32
    bt          r11, XUH_SofGap

XUH_CheckRecovery:
    ldw         r6, sp[SP_RECOVER]
    bf          r6, XUH_Schedule
    sub         r6, r6, 1
    stw         r6, sp[SP_RECOVER]
XUH_Idle:
    waiteu

/* The scheduler and packet paths share this stack frame and register set. */
#include "XUH_HostScheduler.inc"

/* r4: endpoint structure, r6: 0 for IN, 1 for OUT or SETUP. */
XUH_StartTransaction:
    setsr       XS1_SR_FAST_SET(0, 1)   // Resume at once from the ports
    ldw         r5, dp[flag1_port]
    ldap        r11, XUH_RxPid
    setv        res[r0], r11
    bf          r6, XUH_In

/* ------------------------------------------------------------------------ */
/* OUT or SETUP: token and data packet */
XUH_Out:
    ldap        r11, XUH_OutTimeout
    setv        res[r2], r11
    ldap        r11, XUH_OutEnd
    setv        res[r5], r11
XUH_OutAgain:                           // The next transaction of an ISO interval starts here
    ldc         r9, CRC_POLY
    ldc         r7, CRC_INIT
    ldaw        r11, r4[11]
    ldw         r3, r11[8]              // Start-split token (word 19), or 0
    bt          r3, XUH_SplitOut
    ldw         r11, r4[3]
    outpw       res[r1], r11, 24        // Token
    syncr       res[r1]

    ldw         r11, sp[SP_FULL_SPEED]
    bf          r11, XUH_OutLoad
    gettime     r3
    ldc         r11, XUH_FS_TOKEN_DATA_GAP_TICKS
    add         r3, r3, r11
XUH_OutGap:
    gettime     r11
    sub         r11, r11, r3
    ashr        r11, r11, 32
    bt          r11, XUH_OutGap

XUH_OutLoad:
    ldw         r11, r4[4]              // Data PID
    ldw         r8, r4[5]               // End of whole words
    ldw         r6, r4[7]               // Tail bytes << 5: halfwords from TxTail0
    ldw         r3, r4[6]               // Negative word count
    bf          r3, XUH_SmallOut

    /* The rest of the gap between the token and the data */
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    bu          XUH_TxTailBranch

/* bru jumps relative to the next instruction, so it must end where the aligned
 * TxTail0 starts */
.align 64
.skip 62
XUH_TxTailBranch:
    .xtabranch TxTail0, TxTail1, TxTail2, TxTail3
    bru         r6

#define TXD r1
TxTail0:
    ldw         r6, r8[r3]                      // Load first data word
    add         r3, r3, 1                       // Buffer index increment
XUD_IN_TxPid_Tail0:
    outpw       res[TXD], r11, 8                // Output PID to port
    out         res[TXD], r6                    // Output first data word
    crc32       r7, r6, r9                      // Run CRC
    bf          r3, TxLoop0End
TxLoop0:
    ldw         r6, r8[r3]                      // Load last data word
    add         r3, r3, 1
TxLoop0_Out:
    out         res[TXD], r6                    // Output last data word
    crc32       r7, r6, r9
    bt          r3, TxLoop0
TxLoop0End:                                     // Word aligned data (just output CRC)
    crc32       r7, r3, r9                      // R4: 0 (from bt)
    not         r7, r7

XUD_IN_TxCrc_Tail0:
    outpw        res[TXD], r7, 16               // Output CRC
    bu           XUH_OutSent

.align 64
.skip 0
TxTail1:
    ldw         r6, r8[r3]                      // Load first data word
    add         r3, r3, 1                       // Buffer index increment
    // in       r6, res[r5]                     // Get data word
    // testct   r8, res[r5]
XUD_IN_TxPid_Tail1:
    outpw    res[TXD], r11, 8                   // Out PID
    out      res[TXD], r6
    crc32         r7, r6, r9
    //testct   r8, res[r5]
    bf            r3, TxLoop1End
TxLoop1:
    //in       r6, res[r5]                      // Get data word
    //testct   r11, res[r5]
    ldw         r6, r8[r3]                      // Load last data word
    add         r3, r3, 1
    out         res[TXD], r6
    crc32       r7, r6, r9
    bt          r3, TxLoop1
TxLoop1End:
    //inct        r6, res[r5]                     // Input end of stream token
    //in          r6, res[r5]                     // Input tail data
    ldw         r6, r8[r3]                      // Load last data word
    outpw       res[TXD], r6, 8
    crc8        r7, r6, r6, r9
    crc32       r7, r3, r9                      // r3: 0 (from bf)
    not         r7, r7

XUD_IN_TxCrc_Tail1:
    outpw        res[TXD], r7, 16
    bu           XUH_OutSent

.scheduling off
.align 64
.skip 0
TxTail2:
    ldw         r6, r8[r3]                        // Load first data word
    crc32       r7, r6, r9
XUD_IN_TxPid_Tail2:
    outpw       res[TXD], r11, 8                   // Out PID
    out         res[TXD], r6
    add         r3, r3, 1
    bf          r3, TxLoop2End
TxLoop2:
    ldw         r6, r8[r3]                        // Load first data word
    add         r3, r3, 1
    crc32       r7, r6, r9
    out         res[TXD], r6
    bt          r3, TxLoop2

TxLoop2End:
    ldw         r6, r8[r3]                      // Load tail
    crc8        r7, r11, r6, r9
    outpw       res[TXD], r6, 16
    crc8        r7, r11, r11, r9
    crc32       r7, r3, r9                      // r3: 0 (from bf)
    not         r7, r7

XUD_IN_TxCrc_Tail2:
    outpw       res[TXD], r7, 16
    bu          XUH_OutSent

.align 64
.skip 0
TxTail3:
    ldw         r6, r8[r3]                      // Load first data word
    add         r3, r3, 1
XUD_IN_TxPid_Tail3:
    outpw    res[TXD], r11, 8                   // Out PID
    out      res[TXD], r6
    crc32      r7, r6, r9
    bf         r3, TxLoop3End
TxLoop3:
    ldw         r6, r8[r3]                      // Load first data word
    add         r3, r3, 1
    crc32       r7, r6, r9
    out         res[TXD], r6
    bt          r3, TxLoop3
TxLoop3End:
    ldw          r6, r8[r3]                      // Load tail
    crc8         r7, r11, r6, r9
    outpw        res[TXD], r6, 24
    crc8         r7, r11, r11, r9
    crc8         r7, r11, r11, r9
    crc32        r7, r3, r9                // r4: 0 (from bf)
    not          r7, r7
XUD_IN_TxCrc_Tail3:
    outpw        res[TXD], r7, 16
    bu          XUH_OutSent

XUH_SmallOut:                           // Less than one word
    ldw         r8, r8[r3]
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    nop
    bu          XUH_TxTailSmallBranch

.align 64
.skip 62
XUH_TxTailSmallBranch:
    .xtabranch TxTail0s, TxTail1s, TxTail2s, TxTail3s
    bru         r6

//--------------------------------------------------------------------------
.align 64
.skip 0
TxTail0s:                                       // We know this is a < 4 byte packet, so is 0 length packet
                                                // So crc = 0. Note our normal crc calculation works for this, it is
                                                //not a special CRC case, but helps with timing.
    ldc        r8, 0
XUD_IN_TxPid_TailS0:
    outpw      res[TXD], r11, 8                 // PID
    //crc32    r7, r11, r9                      // r11: 0
    //not      r7, r7

XUD_IN_TxCrc_TailS0:
    outpw      res[TXD], r8, 16                 // r5: 0
    bu         XUH_OutSent

.align 64
.skip 0
TxTail1s:
    ldc        	r6, 0
    // One tail byte
    shl 		r8, r8, 8                       // Concat PID and Data
    or  		r11, r11, r8
    shr 		r8, r8, 8
    crc8        r7, r10, r8, r9                 // r10: discarded; r4 is the EP structure
    crc32       r7, r6, r9               		// r6: 0
    not         r7, r7

XUD_IN_TxPid_TailS1:
    outpw     	res[TXD], r11, 16        		// PID
    ///outpw       res[TXD], r6, 16
XUD_IN_TxCrc_TailS1:
    outpw       res[TXD], r7, 16
    bu           XUH_OutSent

.align 64
.skip 0
TxTail2s:
    ldc        r6, 0
    // Two tail byte
    shl         r8, r8, 8
    or          r11, r11, r8
    shr         r8, r8, 8
    //outpw     res[TXD], r11, 8        // PID
    //outpw        res[TXD], r6, 16

    crc8         r7, r8, r8, r9
    crc8         r7, r8, r8, r9
    crc32        r7, r6, r9               // r5: 0
    not          r7, r7
    shr          r6, r7, 8

    shl        r7, r7, 24
    zext       r11, 24
    or         r11, r11, r7
XUD_IN_TxPid_TailS2:
    out     res[TXD], r11
//    outpw        res[TXD], r7, 16

XUD_IN_TxCrc_TailS2:
    outpw      res[TXD], r6, 8
    bu           XUH_OutSent

.align 64
.skip 0
TxTail3s:
    // Calculate all three bytes while they leave the port. Shifting in
    // ones in the final step combines the zero flush and complement.
    ldc         r6, 24
    mkmsk       r10, 32
XUD_IN_TxPid_TailS3:
    outpw       res[TXD], r11, 8
    outpw       res[TXD], r8, 24
    crcn        r7, r8, r9, r6
    crc32       r7, r10, r9
XUD_IN_TxCrc_TailS3:
    outpw       res[TXD], r7, 16
    bu          XUH_OutSent

XUH_OutSent:
    ldw         r11, r4[9]
    bt          r11, XUH_IsoOutSent
    ldap        r11, XUH_OutWord
    mov         r10, r11
    ldc         r9, 0
    bu          XUH_Receive

XUH_IsoOutSent:
    syncr       res[r1]                 // ISO ends with the data CRC, no reply
    ldaw        r10, r4[11]
    ldaw        r10, r10[11]            // r10: word 22 of the slot
    ldw         r3, r10[3]              // Bytes of the interval still to send (word 25)
    bt          r3, XUH_IsoOutNext
    clre
    ldc         r9, 0
    bu          XUH_OutComplete

/* A high-bandwidth interval: the next transaction of up to three. Each one
 * but the last has the whole words of the endpoint's transaction size and
 * the PID MDATA. The PID of the last one tells the device their number
 * (iso_out_transactions() in XUH_EpFun.c makes the same division). Set the
 * slot for it, as the client did for the first one, and wait for the gap
 * that a host leaves between two of its packets. r3: bytes left, not 0. */
XUH_IsoOutNext:
    gettime     r6                      // The gap starts here
    ldw         r8, r10[1]              // Bytes in a transaction (word 23)
    lsu         r11, r8, r3
    bt          r11, XUH_IsoOutMore
    mov         r8, r3                  // The last transaction has the rest
    ldw         r7, r10[4]              // and the PID for the number of transactions (word 26)
    bu          XUH_IsoOutSet
XUH_IsoOutMore:
    shr         r8, r8, 2
    shl         r8, r8, 2
    ldc         r7, USB_PIDn_MDATA
XUH_IsoOutSet:                          // r8: bytes of this transaction, r7: its PID
    sub         r3, r3, r8
    stw         r3, r10[3]
    stw         r7, r4[4]
    shr         r11, r8, 2
    ldw         r3, r4[5]               // The transaction before ended at a word boundary
    ldaw        r3, r3[r11]
    stw         r3, r4[5]               // End of whole words
    neg         r11, r11
    stw         r11, r4[6]              // Negative word count
    zext        r8, 2
    shl         r8, r8, 5
    stw         r8, r4[7]               // Tail bytes << 5
    ldc         r11, XUH_HS_ISO_GAP_TICKS
    add         r6, r6, r11
XUH_IsoOutGap:
    gettime     r11
    sub         r11, r11, r6
    ashr        r11, r11, 32
    bt          r11, XUH_IsoOutGap
    bu          XUH_OutAgain

/* ------------------------------------------------------------------------ */
/* IN: token */
XUH_In:
    ldap        r11, XUH_InTimeout
    setv        res[r2], r11
    ldw         r6, r4[5]
    ldw         r9, r4[9]
    bt          r9, XUH_IsoIn
    ldaw        r11, r4[11]
    ldw         r3, r11[8]              // Start-split token (word 19), or 0
    bt          r3, XUH_SplitIn
    ldap        r11, XUH_InEnd
    setv        res[r5], r11
    ldap        r11, XUH_InWord
    sub         r6, r6, 4               // XUH_InWord stores after counting
    bu          XUH_InToken

/* Count up to the end of the ISO buffer. The 257th word is padding for
 * CRC and the last partial word; a valid packet has at most 256 full words.
 * Do not let a malformed device write past the end before the size check. */
#define ISO_BUFFER_WORDS 257
XUH_IsoIn:
    ldc         r9, ISO_BUFFER_WORDS
    sub         r11, r9, 1
    ldaw        r6, r6[r11]
    neg         r9, r9
    ldap        r11, XUH_IsoInEnd
    setv        res[r5], r11
    ldap        r11, XUH_IsoInWord
XUH_InToken:
    mov         r10, r11
    ldc         r3, CRC_INIT
    ldc         r8, CRC_POLY
    ldw         r11, r4[3]
    outpw       res[r1], r11, 24        // Token

/* ------------------------------------------------------------------------ */
/* Receive the device's answer: a data packet or a handshake. The PID is kept
 * until RxActive falls, as that leaves time for a high-speed device's first
 * word. All of it is done in event handlers, as in lib_xud, so an event can be
 * taken only at waiteu or waitet: never between storing a word and counting it.
 *
 * On entry the host's packet has been output, and
 *   r9  0, or -ISO_BUFFER_WORDS for ISO IN
 *   r10 handler for each word after the PID
 * and the handlers have been set for the timer (no answer), RXD (XUH_RxPid) and
 * RxActive low. An IN has r3 CRC, r6 indexed buffer base and r8 CRC polynomial.
 * On RxActive low, r7 is the PID and r9 has advanced once per word. */
XUH_Receive:
    ldc         r11, 8
    syncr       res[r1]
    setpsc      res[r0], r11            // The PID alone, then words
    gettime     r11
    ldw         r7, sp[SP_RESPONSE_TIMEOUT]
    add         r11, r11, r7
    setd        res[r2], r11            // The scheduler leaves the timer event enabled
    eeu         res[r0]
    waiteu
.align 32
XUH_RxPid:
    in          r7, res[r0]
    mov         r11, r10
    setv        res[r0], r11
    edu         res[r2]
    eeu         res[r5]                 // Now that RxActive is high
    waiteu
.align 32
XUH_InWord:
    in          r10, res[r0]
    CRC32_NEXT(r3, r10, r8, r9)
    stw         r10, r6[r9]
    waiteu

XUH_IsoInWord:
    in          r10, res[r0]
    CRC32_NEXT(r3, r10, r8, r9)
    stw         r10, r6[r9]
    waitet      r9                      // Fall through only when the buffer is full
XUH_IsoDrain:
    ldap        r11, XUH_OutWord        // Drain excess words without storing
    setv        res[r0], r11
    waiteu

/* Count and discard words after an OUT token or an overlong ISO reply. */
XUH_OutWord:
    in          r10, res[r0]
    add         r9, r9, 1
    waiteu

XUH_IsoInEnd:
    ashr        r11, r9, 32
    bf          r11, XUH_IsoOverflow
    ldc         r11, ISO_BUFFER_WORDS
    add         r9, r9, r11             // Restore the common word count and base:
    neg         r11, r11                // one word before the buffer of this transaction,
    ldaw        r6, r6[r11]             // which is not always the buffer of the slot
    bu          XUH_InEnd

XUH_IsoOverflow:
    clre
    in          r11, res[r5]
    endin       r11, res[r0]
    in          r10, res[r0]
    bu          XUH_IsoTooLarge

/* ------------------------------------------------------------------------ */
/* End of the answer to an IN. As above, bru must end where XUH_InTail0 starts. */
.align 16
.skip 4
XUH_InEnd:
    clre
    in          r11, res[r5]            // Clear the port's event
    endin       r11, res[r0]            // r11: bits left in the port
    in          r10, res[r0]            // Exactly one input follows endin
    shr         r7, r7, 24
    bru         r11
.align 16
XUH_InTail0:
    bt          r9, XUH_InWordEnd
    bu          XUH_InNoWords
.align 16
XUH_InTail1:                            // One byte: CRC only, so not stored
    shr         r10, r10, 24
    bu          XUH_InCrc1
.align 16
XUH_InTail2:                            // Two bytes: CRC only, so not stored
    shr         r10, r10, 16
    bu          XUH_InCrc2
.align 16
XUH_InTail3:                            // Three bytes: one of payload
    shr         r10, r10, 8
    ldaw        r6, r6[r9]
    ldc         r5, 4
    st8         r10, r6[r5]
    crc8        r3, r10, r10, r8
XUH_InCrc2:
    crc8        r3, r10, r10, r8
XUH_InCrc1:
    crc8        r3, r10, r10, r8
    ldc         r10, 0
    crc32       r3, r10, r8
    ldc         r10, CRC_RESIDUE
    eq          r3, r3, r10
    bf          r3, XUH_InBadCrc

XUH_InGood:                             // r9: words, r11: bits after them
    ldw         r10, r4[9]
    bt          r10, XUH_IsoInGood
    ldw         r6, r4[4]               // Expected PID
    xor         r10, r6, r7
    bt          r10, XUH_InOtherPid
    ldc         r10, USB_PIDn_ACK
    outpw       res[r1], r10, 8
XUH_InAdvance:
    ldc         r10, DATA_PID_TOGGLE
    xor         r10, r7, r10
    stw         r10, r4[4]
    bu          XUH_InComplete

XUH_InOtherPid:                         // Not the expected PID: is it the other one?
    ldc         r3, DATA_PID_TOGGLE
    eq          r10, r10, r3            // DATA0 and DATA1 differ only by 0x88
    bf          r10, XUH_InSplitData
    // Both control data and repeated bulk data need the same prompt ACK.
    // Decide whether to keep the packet after launching the handshake.
    ldc         r10, USB_PIDn_ACK
    outpw       res[r1], r10, 8
    ldw         r10, r4[8]
    bf          r10, XUH_InAdvance      // Control endpoint: no toggle check
    bu          XUH_Pending             // Repeated bulk packet: drop and retry

/* The packet ended on a word boundary. r10 is its last word, if the RxActive
 * event was taken before that word's event, or else a copy of the last word
 * XUH_InWord read: the CRC tells which. The order of two ready events is not
 * documented. */
XUH_InWordEnd:
    mov         r5, r3
    crc32       r5, r11, r8             // r11 is 0
    ldc         r11, CRC_RESIDUE
    eq          r5, r5, r11
    ldc         r11, 0
    bt          r5, XUH_InGood          // CRC complete: r10 is a copy
/* r6 is the address that XUH_InWord stores to, as at XUH_InEnd. It is not
 * always the start of the buffer: see XUH_SplitInPeriodicComplete. So no
 * code from XUH_InEnd to here changes r6. */
XUH_InWordUnread:
    crc32       r3, r10, r8
    crc32       r3, r11, r8
    ldc         r5, CRC_RESIDUE
    eq          r3, r3, r5
    bf          r3, XUH_InBadCrc
    add         r9, r9, 1
    stw         r10, r6[r9]
    bu          XUH_InGood

XUH_InNoWords:                          // A handshake, unless its one word is unread
    ldc         r5, USB_PIDn_DATA0
    eq          r5, r5, r7
    bt          r5, XUH_InWordUnread
    ldw         r5, r4[9]
    bt          r5, XUH_IsoInNoWords
    ldc         r5, USB_PIDn_NAK
    eq          r5, r5, r7
    bt          r5, XUH_InNak
    ldc         r5, USB_PIDn_DATA1
    eq          r5, r5, r7
    bt          r5, XUH_InWordUnread
    ldc         r5, USB_PIDn_STALL
    eq          r5, r5, r7
    ldc         r9, 0
    bf          r5, XUH_InNyet
    sub         r9, r9, -XFER_STALL
    bu          XUH_InComplete

/* ISO has no handshakes. A one-word packet with the PID DATA1 or DATA2 is a
 * transaction before the last one of a high-bandwidth interval. */
XUH_IsoInNoWords:
    ldc         r5, USB_PIDn_DATA1
    eq          r5, r5, r7
    bt          r5, XUH_InWordUnread
    ldc         r5, USB_PIDn_DATA2
    eq          r5, r5, r7
    bt          r5, XUH_InWordUnread
    bu          XUH_InProtocol

/* ISO has no ACK, toggle or retry. A high-bandwidth interval has up to three
 * transactions, and the PID of each tells how many follow it: DATA2, DATA1
 * and DATA0, or DATA1 and DATA0, or DATA0 alone. Word 4 of the slot is the
 * PID that the next transaction must have, or 0 for the first one. Each
 * transaction after the first is received at the next word boundary in the
 * buffer: word 25 has the words before it, and the client closes the gaps
 * (see collect() in XUH_EpFun.c), for which word 26 has the bytes of the
 * transactions before the last one. An error in a transaction ends the
 * interval. r7: PID, r9 whole words and r11 trailing bits of a packet with
 * a good CRC. */
XUH_IsoInGood:
    shl         r9, r9, 2
    shr         r11, r11, 3
    add         r9, r9, r11
    sub         r9, r9, 2               // r9: bytes, without the CRC16
    ldaw        r10, r4[11]
    ldaw        r10, r10[11]            // r10: word 22 of the slot
    ldw         r3, r10[1]              // Limit of one transaction (word 23)
    lsu         r3, r3, r9
    bt          r3, XUH_IsoTooLarge
    ldw         r6, r4[4]               // r6: the PID that this transaction must have, or 0
    ldc         r3, USB_PIDn_DATA0
    eq          r3, r3, r7
    bf          r3, XUH_IsoInMore
    ldc         r3, USB_PIDn_DATA1      // DATA0: the last transaction, but not after DATA2
    eq          r3, r3, r6
    bt          r3, XUH_InProtocol
    ldw         r3, r10[4]              // Add the bytes of the transactions before it
    mov         r6, r3
    zext        r6, 16
    add         r9, r9, r6
    shr         r3, r3, 16
    add         r9, r9, r3
    bu          XUH_Complete

XUH_IsoInMore:
    ldc         r3, USB_PIDn_DATA1
    eq          r3, r3, r7
    bf          r3, XUH_IsoInData2
    bf          r6, XUH_IsoInFirstOfTwo
    ldc         r3, USB_PIDn_DATA1
    eq          r3, r3, r6
    bf          r3, XUH_InProtocol      // DATA1 where DATA0 must follow
    ldw         r8, r10[4]              // The second of three
    shl         r3, r9, 16
    or          r8, r8, r3
    ldc         r6, USB_PIDn_DATA0
    bu          XUH_IsoInNext
XUH_IsoInFirstOfTwo:
    ldw         r3, r10[2]              // Transactions of the endpoint (word 24)
    eq          r3, r3, 1
    bt          r3, XUH_InProtocol
    mov         r8, r9
    ldc         r6, USB_PIDn_DATA0
    bu          XUH_IsoInNext
XUH_IsoInData2:
    ldc         r3, USB_PIDn_DATA2
    eq          r3, r3, r7
    bf          r3, XUH_InProtocol      // Not a data PID of an ISO IN
    bt          r6, XUH_InProtocol      // DATA2 can only be the first
    ldw         r3, r10[2]
    eq          r3, r3, 3
    bf          r3, XUH_InProtocol
    mov         r8, r9
    ldc         r6, USB_PIDn_DATA1

/* Send the IN token of the next transaction of the interval. The packet
 * handlers disabled all events, and XUH_RxPid changed the vector of RXD.
 * r6: the PID that it must have, r8: the bytes of the transactions so far
 * (word 26), r9: the bytes of this one, r10: word 22 of the slot. */
XUH_IsoInNext:
    stw         r6, r4[4]
    stw         r8, r10[4]
    add         r9, r9, 3
    shr         r9, r9, 2
    ldw         r3, r10[3]              // Words in the buffer before this transaction (word 25)
    add         r3, r3, r9
    stw         r3, r10[3]
    eeu         res[r2]                 // For the response timeout
    ldw         r5, dp[flag1_port]
    ldap        r11, XUH_RxPid
    setv        res[r0], r11
    ldw         r6, r4[5]
    ldaw        r6, r6[r3]              // The buffer of the next transaction
    bu          XUH_IsoIn

/* r9 whole words and r11 trailing bits (including CRC16), or error and 0.
 * Give the scheduler a single result for either transfer direction. */
XUH_InComplete:
    ashr        r3, r9, 32
    bt          r3, XUH_Complete
    shl         r9, r9, 2
    shr         r11, r11, 3
    add         r9, r9, r11
    sub         r9, r9, 2               // Exclude CRC16
    bu          XUH_Complete
XUH_IsoTooLarge:
    ldc         r9, 0
    sub         r9, r9, -XFER_SIZE
    bu          XUH_Complete

XUH_InBadCrc:
    ldw         r6, r4[9]
    bf          r6, XUH_InRetry
    ldc         r9, 0
    sub         r9, r9, -XFER_CRC
    ldc         r11, 0
    bu          XUH_InComplete

XUH_InProtocol:
    ldc         r9, 0
    sub         r9, r9, -XFER_PROTOCOL
    ldc         r11, 0
    bu          XUH_InComplete

XUH_InTimeout:
    clre
    setc        res[r0], XS1_SETC_RUN_CLRBUF
    ldc         r9, 0
    sub         r9, r9, -XFER_TIMEOUT
    ldc         r11, 0
    bu          XUH_InComplete

/* ------------------------------------------------------------------------ */
/* End of the answer to an OUT or SETUP */
XUH_OutEnd:
    clre
    in          r11, res[r5]
    endin       r11, res[r0]
    in          r10, res[r0]
    shr         r7, r7, 24
    or          r9, r9, r11
    bt          r9, XUH_OutProtocol     // Longer than a handshake
    ldc         r6, USB_PIDn_ACK
    eq          r6, r6, r7
    bt          r6, XUH_OutComplete     // r9 is 0
    ldc         r6, USB_PIDn_NAK
    eq          r6, r6, r7
    bt          r6, XUH_Pending
    ldc         r6, USB_PIDn_NYET       // Accepted; the next OUT may be NAKed
    eq          r6, r6, r7
    bt          r6, XUH_OutComplete
    ldc         r6, USB_PIDn_STALL
    eq          r6, r6, r7
    bf          r6, XUH_OutProtocol
    sub         r9, r9, -XFER_STALL
    bu          XUH_OutComplete
XUH_OutProtocol:
    ldc         r9, 0
    sub         r9, r9, -XFER_PROTOCOL
    bu          XUH_OutComplete

XUH_OutTimeout:
    clre
    setc        res[r0], XS1_SETC_RUN_CLRBUF
    ldc         r9, 0
    sub         r9, r9, -XFER_TIMEOUT
    bu          XUH_OutComplete

/* ------------------------------------------------------------------------ */
/* Split transactions: a full-speed device behind a high-speed hub. The host
 * gives a transaction to the hub with a start-split, and gets its result
 * with a complete-split in a later microframe:
 *
 *   start-split:     SPLIT token, token, data packet (OUT or SETUP); the hub
 *                    answers ACK, or NAK if it cannot take the transaction
 *   complete-split:  SPLIT token, token; the hub answers with the handshake
 *                    of the device or with its data packet, for which the
 *                    host sends no handshake, or NYET if it has no result yet
 *
 * The slot has the two SPLIT tokens. Word 21 is 1 from the ACK of a
 * start-split until the complete-split has a result. A slot is deferred to
 * the next tick after that ACK and after a NYET: XUH_Defer. None of this
 * adds an instruction to the time-critical paths of the other slots.
 *
 * An interrupt IN slot (one with a service period) has periodic split
 * transactions. The hub gives no handshake to the start-split, and has the
 * result two to four microframes later:
 *
 *   tick Y      start-split, in a tick that is a multiple of the period,
 *               which is the first microframe of a frame
 *   tick Y+1    nothing
 *   tick Y+2    complete-split
 *   tick Y+3    complete-split, if the one before gave NYET
 *   tick Y+4    complete-split, if the one before gave NYET
 *
 * Word 21 of such a slot is sofCounter at the start-split, with bit 31 set
 * so that it is not 0. Each turn of the slot gets the row of this table from
 * the ticks since then (SPLIT_TICKS), not from the number of its turns: see
 * XUH_SplitInPeriodic. After tick Y+4 the transfer ends with XFER_MISSED.
 *
 * A complete-split can give the first part of the data with the PID MDATA,
 * and the next one the rest. The first part stays at the start of the
 * buffer, and the rest goes to the next word boundary after it: the client
 * moves it down. Word 22 has the number of bytes of the first part. After a
 * NAK, or NYET to the last complete-split, the slot sleeps until its next
 * period. */

/* Send the SPLIT token in r3 and wait for the gap before the next token */
#define SPLIT_TOKEN(gap) \
    out         res[r1], r3 ; \
    syncr       res[r1] ; \
    gettime     r3 ; \
    ldc         r11, XUH_HS_SPLIT_GAP_TICKS ; \
    add         r3, r3, r11 ; \
gap: \
    gettime     r11 ; \
    sub         r11, r11, r3 ; \
    ashr        r11, r11, 32 ; \
    bt          r11, gap

/* OUT or SETUP. r3: start-split token, r11: word 11 of the slot. The CRC
 * registers r7 and r9 are ready for XUH_OutLoad. */
XUH_SplitOut:
    ldw         r6, r11[10]             // State (word 21)
    ldw         r8, r11[9]              // Complete-split token (word 20)
    ldap        r11, XUH_SplitEnd
    setv        res[r5], r11
    bt          r6, XUH_SplitOutComplete
    SPLIT_TOKEN(XUH_SplitOutGap)
    ldw         r11, r4[3]
    outpw       res[r1], r11, 24        // Token
    syncr       res[r1]
    nop                                 // The gap before the data, as without a split
    bu          XUH_OutLoad
XUH_SplitOutComplete:
    mov         r3, r8
    SPLIT_TOKEN(XUH_SplitOutCompleteGap)
XUH_SplitToken:                         // The token alone: the hub answers with a handshake
    ldw         r11, r4[3]
    outpw       res[r1], r11, 24
    ldap        r11, XUH_OutWord
    mov         r10, r11
    ldc         r9, 0
    bu          XUH_Receive

/* IN. r3: start-split token, r11: word 11 of the slot, r6: buffer, r9: 0.
 * The complete-split uses the receive path of an IN without a split. */
XUH_SplitIn:
    ldw         r10, r11[10]            // State (word 21)
    ldw         r8, r11[6]              // Service period (word 17)
    bt          r8, XUH_SplitInPeriodic
    bt          r10, XUH_SplitInComplete
    ldap        r11, XUH_SplitEnd
    setv        res[r5], r11
    SPLIT_TOKEN(XUH_SplitInGap)
    bu          XUH_SplitToken
XUH_SplitInComplete:
    ldw         r3, r11[9]              // Complete-split token (word 20)
    ldap        r11, XUH_InEnd
    setv        res[r5], r11
    SPLIT_TOKEN(XUH_SplitInCompleteGap)
    ldap        r11, XUH_InWord
    sub         r6, r6, 4               // XUH_InWord stores after counting
    bu          XUH_InToken

/* Interrupt IN. r10: state, r8: service period, and as for XUH_SplitIn.
 *
 * The state of such a slot is sofCounter at its start-split, with bit 31
 * set so that it is not 0. The hub has the result only in the ticks 2 to 4
 * after the start-split. So the tick decides what a turn of the slot does,
 * not the number of its turns: a slot gets no turn in a tick that the other
 * slots fill. SPLIT_TICKS gives the ticks since the start-split. */
#define SPLIT_TICKS(ticks, state) \
    ldw         ticks, dp[sofCounter] ; \
    sub         ticks, ticks, state ; \
    shl         ticks, ticks, 1 ; \
    shr         ticks, ticks, 1

XUH_SplitInPeriodic:
    bt          r10, XUH_SplitInPeriodicNext
    ldw         r7, dp[sofCounter]      // Start only in a tick that is a multiple of the period
    sub         r10, r7, 1
    sub         r8, r8, 1
    and         r10, r10, r8
    bt          r10, XUH_Pending        // The slot sleeps until that tick
    stw         r10, r11[11]            // r10 is 0: no first part of the data
    ldc         r8, 1
    bitrev      r8, r8
    or          r7, r7, r8
    stw         r7, r11[10]
    SPLIT_TOKEN(XUH_SplitInPeriodicGap)
    ldw         r11, r4[3]
    outpw       res[r1], r11, 24        // Token. The hub gives no handshake.
    syncr       res[r1]
    bu          XUH_Defer
XUH_SplitInPeriodicNext:
    SPLIT_TICKS(r7, r10)
    ldc         r8, 2
    lsu         r8, r7, r8
    bt          r8, XUH_Defer           // The tick after the start-split: nothing
    ldc         r8, 4
    lsu         r8, r8, r7
    bt          r8, XUH_SplitInPeriodicLate
XUH_SplitInPeriodicComplete:
    ldw         r7, r11[11]             // After a first part, receive at the next word boundary
    add         r7, r7, 3
    shr         r7, r7, 2
    ldaw        r6, r6[r7]
    bu          XUH_SplitInComplete
/* No turn in the three ticks of the complete-splits. The hub does not keep
 * the result, and the device has its handshake from the hub: data can be
 * lost, and the data toggles can be different. That is an error. r9 is 0. */
XUH_SplitInPeriodicLate:
    stw         r9, r11[10]
    sub         r9, r9, -XFER_MISSED
    bu          XUH_Complete

/* End of the hub's handshake to a start-split, or to the complete-split of
 * an OUT or SETUP */
XUH_SplitEnd:
    clre
    in          r11, res[r5]
    endin       r11, res[r0]
    in          r10, res[r0]
    shr         r7, r7, 24
    or          r9, r9, r11
    bt          r9, XUH_OutProtocol     // Longer than a handshake
    ldaw        r10, r4[11]
    ldw         r6, r10[10]
    bt          r6, XUH_SplitOutResult
    ldc         r6, USB_PIDn_NAK        // The hub cannot take the transaction now
    eq          r6, r6, r7
    bt          r6, XUH_Pending
    ldc         r6, USB_PIDn_ACK
    eq          r6, r6, r7
    bf          r6, XUH_OutProtocol
    ldc         r6, 1
    stw         r6, r10[10]
    bu          XUH_Defer
XUH_SplitOutResult:
    ldc         r6, USB_PIDn_NYET       // No result yet
    eq          r6, r6, r7
    bt          r6, XUH_Defer
    stw         r9, r10[10]             // r9 is 0: each other answer ends the split
    ldc         r6, USB_PIDn_ACK
    eq          r6, r6, r7
    bt          r6, XUH_OutComplete
    ldc         r6, USB_PIDn_NAK        // From the device: start again
    eq          r6, r6, r7
    bt          r6, XUH_Pending
    ldc         r6, USB_PIDn_STALL
    eq          r6, r6, r7
    bf          r6, XUH_OutProtocol
    sub         r9, r9, -XFER_STALL
    bu          XUH_OutComplete

/* A data packet whose PID is not the expected one or its toggle. That is
 * each data packet on a slot with split transactions: see
 * XUH_SPLIT_IN_PID_FLAG. r7: PID, r9 and r11: the length, for XUH_InComplete. */
XUH_InSplitData:
    ldw         r6, r4[4]
    shr         r10, r6, 8
    bf          r10, XUH_InProtocol     // Not a slot with split transactions
    ldc         r10, USB_PIDn_MDATA
    eq          r10, r10, r7
    bt          r10, XUH_InSplitPartial
    zext        r6, 8                   // The expected PID
    xor         r10, r6, r7
    bf          r10, XUH_InSplitAdvance
    ldc         r3, DATA_PID_TOGGLE
    eq          r10, r10, r3
    bf          r10, XUH_InProtocol
    ldw         r10, r4[8]
    bf          r10, XUH_InSplitAdvance // Control endpoint: no toggle check
    ldaw        r10, r4[11]             // A packet that was received before: drop it
    ldc         r6, 0
    stw         r6, r10[10]
    bu          XUH_Pending
XUH_InSplitAdvance:
    ldc         r10, DATA_PID_TOGGLE
    xor         r10, r7, r10
    ldc         r6, XUH_SPLIT_IN_PID_FLAG
    or          r10, r10, r6
    stw         r10, r4[4]
    shl         r9, r9, 2               // The length, as XUH_InComplete makes it,
    shr         r11, r11, 3
    add         r9, r9, r11
    sub         r9, r9, 2
    ldaw        r10, r4[11]
    ldw         r6, r10[11]             // and the first part, if there was one
    add         r9, r9, r6
    bu          XUH_Complete

/* The first part of the data of an interrupt IN, with the PID MDATA: the
 * next complete-split has the rest. There is only one first part, and no
 * complete-split after tick 4. */
XUH_InSplitPartial:
    shl         r9, r9, 2
    shr         r11, r11, 3
    add         r9, r9, r11
    sub         r9, r9, 2
    ldaw        r10, r4[11]
    ldw         r6, r10[6]              // Service period (word 17)
    bf          r6, XUH_InProtocol      // Not an interrupt slot
    ldw         r6, r10[11]
    bt          r6, XUH_InProtocol
    ldw         r6, r10[10]
    SPLIT_TICKS(r3, r6)
    ldc         r6, 4
    lsu         r3, r3, r6
    bf          r3, XUH_InProtocol
    stw         r9, r10[11]
    bu          XUH_Defer

/* NAK to an IN. In a complete-split it is the answer of the device: start
 * again. The state of a slot with no split transactions is always 0. */
XUH_InNak:
    ldaw        r10, r4[11]
    ldc         r6, 0
    stw         r6, r10[10]
    bu          XUH_Pending

/* A handshake to an IN that is not NAK or STALL. r9: 0. NYET to a
 * complete-split: the hub has no result yet. */
XUH_InNyet:
    ldc         r5, USB_PIDn_MDATA      // A first part of one word, not yet read
    eq          r5, r5, r7
    bt          r5, XUH_InWordUnread
    ldaw        r10, r4[11]
    ldw         r3, r10[10]
    bf          r3, XUH_InProtocol      // Not in a complete-split
    ldc         r6, USB_PIDn_ERR
    eq          r6, r6, r7
    bt          r6, XUH_InSplitErr
    ldc         r6, USB_PIDn_NYET
    eq          r6, r6, r7
    bf          r6, XUH_InProtocol
/* A NYET. r10: word 11 of the slot, r3: state. Make the complete-split again
 * in the next tick. An interrupt slot has them up to tick 4 after its start-split.
 * After that it starts again in its next period, as after a NAK. */
XUH_InSplitAgain:
    ldw         r6, r10[6]              // Service period (word 17)
    bf          r6, XUH_Defer
    SPLIT_TICKS(r6, r3)
    ldc         r3, 4
    lsu         r6, r6, r3
    bt          r6, XUH_Defer
    bu          XUH_InNak

/* ERR. r10: word 11 of the slot. For an interrupt endpoint, the hub got a
 * damaged packet from the device, or none: as if the device had no data. A
 * hub gives no ERR for a control or bulk transaction. A slot with no service
 * period would be tried again with no end, so there it is an error. */
XUH_InSplitErr:
    ldw         r6, r10[6]              // Service period (word 17)
    bt          r6, XUH_InNak
    bu          XUH_InProtocol

/* Data with a bad CRC. The hub keeps the data of a control or bulk split
 * transaction, so the complete-split is made again. It does not keep the
 * data of an interrupt endpoint: the next complete-split gives the rest of
 * the data, or nothing. The packet is lost and the device has its
 * handshake, so that is an error, as XUH_SplitInPeriodicLate is. */
XUH_InRetry:
    ldaw        r10, r4[11]
    ldw         r3, r10[10]
    bf          r3, XUH_Pending
    ldw         r6, r10[6]              // Service period (word 17)
    bf          r6, XUH_Defer
    ldc         r9, 0
    stw         r9, r10[10]
    sub         r9, r9, -XFER_CRC
    bu          XUH_Complete

.size XUH_IoLoop, .-XUH_IoLoop
.cc_bottom XUH_IoLoop.func
