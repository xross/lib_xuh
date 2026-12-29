/* Round-robin host scheduler, included in XUH_IoLoop.
 *
 * At high speed, keep serving ready slots while another transaction fits.
 * At full speed, serve at most one slot per eligible tick. Completion posts
 * the result in the slot. Only a blocking client needs a channel notification.
 * ISO uses the same deferred bitmap to limit service to one packet per slot
 * in each eligible microframe, even when the client immediately re-arms it.
 *
 * r0, r1 and r2 remain the RXD port, TXD port and timer throughout.
 * r4 identifies the selected endpoint until the transaction ends.
 */

/* Only ISO slots specify a maximum IN length. Allow for a 1024-byte
 * payload with worst-case bit stuffing (20 us), the response timeout and
 * the overhead, to which xuh_scanExtraTicks adds the time to scan more than
 * XUH_SCAN_FREE_SLOTS slots. Times are in 100 MHz reference ticks. */
#define HS_RESERVE_TICKS    (2000 + XUH_HS_RESPONSE_TIMEOUT_TICKS + XUH_HS_OVERHEAD_TICKS)
#define HS_RESCAN_TICKS     400         /* Sleep 4 us when no slot is ready */

/* A NAK, bad CRC or repeated packet leaves the slot ready. Skip just this
 * slot for the rest of the tick. A slot with a service period then sleeps
 * until a tick that is a multiple of the period: see XUH_Schedule. */
XUH_Pending:
    ldw         r7, sp[SP_SLOT_BIT]
    ldw         r3, sp[SP_DEFERRED]
    or          r3, r3, r7
    stw         r3, sp[SP_DEFERRED]
    ldaw        r10, r4[11]
    ldw         r10, r10[6]             // Service period (word 17)
    bf          r10, XUH_EndTurn
    ldw         r10, sp[SP_SLEEPING]
    or          r10, r10, r7
    stw         r10, sp[SP_SLEEPING]
    bu          XUH_EndTurn

/* r9: payload bytes for IN, 0 for OUT or SETUP, or a negative error. */
XUH_OutComplete:
XUH_Complete:
    ldaw        r10, r4[11]             // Client state, result, service tick
    stw         r9, r10[1]
    ldw         r3, dp[sofCounter]
    sub         r3, r3, 1
    stw         r3, r10[2]
    ldw         r3, r10[0]
    ldw         r11, r4[0]
    ldc         r10, 0
    stw         r10, r11[0]             // Publish result and release the buffer
    eq          r3, r3, XUH_SLOT_BLOCKING
    bf          r3, XUH_EndTurn         // No further slot access for async
    ldw         r11, r4[1]
    out         res[r11], r9

XUH_EndTurn:
    clrsr       XS1_SR_FAST_SET(0, 1)
    ldw         r11, sp[SP_FULL_SPEED]
    bt          r11, XUH_RestoreTick
    eeu         res[r2]                 // Packet handlers disabled all events
    bu          XUH_HsRescan

XUH_RestoreTick:
    ldw         r11, sp[SP_NEXT_TIME]   // Restore the absolute deadline, not now + 125 us
    setd        res[r2], r11
XUH_WaitForTick:
    ldap        r11, XUH_Tick
    setv        res[r2], r11
    eeu         res[r2]
    waiteu

/* The scan positions are the connected slots: xuh_scanIndex has the channel
 * array index of each, the OUT slots and then the IN slots, and xuh_scanCount
 * their number. XUH_Manager() sets both. A position that is not ready takes
 * 14 instructions, which XUH_SCAN_SLOT_TICKS allows for. */

/* Each tick starts with no slot deferred but those that sleep. A sleeping
 * slot is ready, so its entry in the channel array is its structure. Wake it
 * in a tick that is a multiple of its period. A slot that is awake stays
 * awake until it had its turn: if the other slots give it none in this tick,
 * it is tried in a tick after it, not at the next multiple. The period is
 * the longest time that the device allows between two tries, so a late try
 * must not become a missed one. This takes two instructions when no slot
 * sleeps, and 17 more for each one that does. */
XUH_Schedule:
    ldw         r3, sp[SP_SLEEPING]
    bf          r3, XUH_Woken
    ldw         r5, sp[SP_CHANS]
    ldw         r10, dp[sofCounter]
    sub         r10, r10, 1             // r10: this tick
    mov         r7, r3                  // r7: sleeping slots not yet looked at
XUH_WakeNext:
    clz         r6, r7
    ldc         r9, 31
    sub         r6, r9, r6              // r6: scan position of the last of them
    ldc         r9, 1
    shl         r9, r9, r6
    andnot      r7, r9
    ldaw        r11, dp[xuh_scanIndex]
    ldw         r8, r11[r6]
    ldw         r4, r5[r8]
    bf          r4, XUH_Wake            // No transfer on the slot now
    ldaw        r11, r4[11]
    ldw         r11, r11[6]             // Service period (word 17)
    bf          r11, XUH_Wake
    sub         r11, r11, 1
    and         r11, r11, r10
    bt          r11, XUH_WakeSkip       // Not a multiple of the period
XUH_Wake:
    andnot      r3, r9
XUH_WakeSkip:
    bt          r7, XUH_WakeNext
    stw         r3, sp[SP_SLEEPING]
XUH_Woken:
    stw         r3, sp[SP_DEFERRED]
    ldw         r10, sp[SP_FULL_SPEED]
    bt          r10, XUH_Scan

/* Check the signed time remaining on every pass, including idle wakeups.
 * Only XUH_Tick advances SP_NEXT_TIME. The timer event can be taken only
 * at waiteu, after its deadline and handler have both been set. */
XUH_HsRescan:
    ldw         r6, sp[SP_NEXT_TIME]
    ldc         r7, HS_RESERVE_TICKS
    ldw         r10, dp[xuh_scanExtraTicks]
    add         r7, r7, r10
    gettime     r11
    sub         r6, r6, r11
    sub         r6, r6, r7
    ashr        r6, r6, 32
    bt          r6, XUH_RestoreTick
    ldw         r3, sp[SP_DEFERRED]

XUH_Scan:
    ldc         r10, XUH_TICK
    stw         r10, sp[SP_TIMED_OFFSET]
    ldw         r5, sp[SP_CHANS]
    ldw         r6, sp[SP_SCAN]         // r6: scan position
    ldw         r7, dp[xuh_scanCount]   // r7: positions left
XUH_ScanNext:
    ldaw        r11, dp[xuh_scanIndex]
    ldw         r8, r11[r6]             // Channel array index of this position
    ldw         r4, r5[r8]
    ldc         r9, 1
    shl         r9, r9, r6              // Slot bit, before advancing the scan
    and         r11, r3, r9
    add         r6, r6, 1
    ldw         r10, dp[xuh_scanCount]
    eq          r10, r6, r10
    bf          r10, XUH_ScanAdvanced
    ldc         r6, 0                   // After the last position comes the first
XUH_ScanAdvanced:
    bt          r11, XUH_ScanSkip
    bf          r4, XUH_ScanSkip
    ldw         r11, r4[9]              // ISO period in microframes
    bf          r11, XUH_ScanFound
    ldw         r10, r4[11]
    eq          r10, r10, XUH_SLOT_TIMED
    bt          r10, XUH_ScanTimed

    /* ISO periods are powers of two. Anchor their phase at microframe 0.
     * XUH_Tick has already incremented sofCounter for the current tick. */
    sub         r11, r11, 1
    ldw         r10, dp[sofCounter]
    sub         r10, r10, 1
    and         r11, r11, r10
    bt          r11, XUH_ScanSkip
    or          r3, r3, r9
    stw         r3, sp[SP_DEFERRED]
    bu          XUH_ScanFound

/* A timed slot has already been checked for interval alignment. Compare
 * ticks modulo 2^32. Save the earliest request, irrespective of scan order. */
XUH_ScanTimed:
    ldaw        r10, r4[11]
    ldw         r11, r10[2]
    ldw         r8, dp[sofCounter]
    sub         r8, r8, 1
    sub         r11, r11, r8
    ashr        r8, r11, 32
    bt          r8, XUH_TimedMiss
    bt          r11, XUH_ScanSkip
    ldw         r10, r10[4]
    ldw         r11, sp[SP_TIMED_OFFSET]
    lsu         r11, r10, r11
    bf          r11, XUH_ScanSkip
    stw         r4, sp[SP_TIMED_EP]
    stw         r10, sp[SP_TIMED_OFFSET]
    stw         r9, sp[SP_TIMED_BIT]
XUH_ScanSkip:
    sub         r7, r7, 1
    bt          r7, XUH_ScanNext
    ldw         r10, sp[SP_FULL_SPEED]
    bt          r10, XUH_Idle           // Full speed: tick timer still armed
    ldw         r10, sp[SP_TIMED_OFFSET]
    ldc         r11, XUH_TICK
    lsu         r8, r10, r11
    bt          r8, XUH_ArmTimed

    /* A client may still be preparing its next packet. The admission
     * check above leaves more than a scan and this delay before the SOF. */
    gettime     r6
    ldc         r7, HS_RESCAN_TICKS
    add         r6, r6, r7
    setd        res[r2], r6
    ldap        r11, XUH_HsRescan
    setv        res[r2], r11
    waiteu

/* The slot owns the timer until its offset. Never slide a late packet into
 * the next interval or consume the time reserved for the next SOF. */
XUH_ArmTimed:
    ldw         r4, sp[SP_TIMED_EP]
    ldw         r8, sp[SP_NEXT_TIME]
    sub         r11, r11, r10
    // SubmitIsoAt already reserved the wire time for this payload.
    sub         r8, r8, r11
    // Allow 1 us to commit the slot, set the timer and reach waiteu
    // (85 issue slots at the minimum supported issue rate).
    ldc         r9, 100
    gettime     r11
    sub         r11, r8, r11
    sub         r11, r11, r9
    ashr        r11, r11, 32
    bt          r11, XUH_TimedMiss
    ldw         r9, sp[SP_TIMED_BIT]
    stw         r9, sp[SP_SLOT_BIT]
    or          r3, r3, r9
    stw         r3, sp[SP_DEFERRED]
    ldaw        r6, r4[11]
    ldw         r6, r6[3]
    eq          r6, r6, 0
    setd        res[r2], r8
    ldap        r11, XUH_StartTransaction
    setv        res[r2], r11
    waiteu
XUH_TimedMiss:
    clre
    ldc         r9, -XFER_MISSED
    neg         r9, r9
    bu          XUH_Complete
XUH_ScanFound:
    stw         r6, sp[SP_SCAN]         // Advance even if the transaction needs a retry
    stw         r9, sp[SP_SLOT_BIT]
    ldaw        r6, r4[11]
    ldw         r6, r6[3]               // IN slot flag (word 14)
    eq          r6, r6, 0               // Fall through to XUH_StartTransaction
