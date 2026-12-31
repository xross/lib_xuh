/* Round-robin host scheduler, included in XUH_IoLoop.
 *
 * At high speed, keep serving ready slots while another transaction fits.
 * At full speed, serve at most one slot per eligible tick. Completion posts
 * the result in the slot. Only a blocking client needs a channel notification.
 * ISO uses the same deferred bitmap to limit service to one interval per slot
 * in each eligible microframe, even when the client immediately re-arms it.
 * The up to three transactions of a high-bandwidth interval are one turn.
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

/* The retry time in a tick. A time of a tick or more has the effect of a
 * tick, because each tick starts with no slot refused, and ldc cannot load
 * a value of more than 16 bits. */
#if XUH_HS_RETRY_TICKS > XUH_TICK
#define HS_RETRY_TICKS      XUH_TICK
#else
#define HS_RETRY_TICKS      XUH_HS_RETRY_TICKS
#endif

/* A NAK, bad CRC or repeated packet leaves the slot ready. Defer just this
 * slot, so that the others get their turn. A slot with a service period then
 * sleeps until a tick that is a multiple of the period: see XUH_Schedule.
 * Any other slot is refused: at high speed the scan lets the refused slots
 * try again together, when it finds no other slot ready and no timed
 * transfer to arm (see XUH_ScanSkip), and XUH_HS_RETRY_TICKS or more after
 * the last time that one was added to them. No slot is thus tried again
 * sooner than that after its own refusal in the same tick. XUH_Schedule lets
 * all the refused slots try again at the start of each tick, so the time is
 * not kept from one tick to the next: the time since a refusal is then
 * HS_RESERVE_TICKS less the transaction that was refused, which can be a
 * long OUT packet. The time is for the slot, not the device: a slot that was
 * let through can be tried less than that after a later refusal of another
 * slot, and a refusal of a slot with a service period does not move the
 * time. At full speed a slot gets one try in a tick. */
XUH_Pending:
    ldw         r7, sp[SP_SLOT_BIT]
    ldw         r3, sp[SP_DEFERRED]
    or          r3, r3, r7
    stw         r3, sp[SP_DEFERRED]
    ldaw        r10, r4[11]
    ldw         r10, r10[6]             // Service period (word 17)
    bt          r10, XUH_PendingSleep
    ldw         r10, sp[SP_REFUSED]
    or          r10, r10, r7
    stw         r10, sp[SP_REFUSED]
    gettime     r11
    ldc         r6, HS_RETRY_TICKS
    add         r11, r11, r6
    stw         r11, sp[SP_RETRY_TIME]
    bu          XUH_EndTurn
XUH_PendingSleep:
    ldw         r10, sp[SP_SLEEPING]
    or          r10, r10, r7
    stw         r10, sp[SP_SLEEPING]
    bu          XUH_EndTurn

/* Defer the slot for the rest of this tick: a split transaction that the hub
 * has accepted, or has no result for yet. */
XUH_Defer:
    ldw         r7, sp[SP_SLOT_BIT]
    ldw         r3, sp[SP_DEFERRED]
    or          r3, r3, r7
    stw         r3, sp[SP_DEFERRED]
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
 * in a tick that is a multiple of its period, or at once when the client
 * asked to cancel its transfer. A slot that is awake stays awake until it
 * had its turn: if the other slots give it none in this tick, it is tried in
 * a tick after it, not at the next multiple. The period is the longest time
 * that the device allows between two tries, so a late try must not become a
 * missed one. This takes two instructions when no slot sleeps, and 19 more
 * for each one that does. */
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
    ldw         r8, r11[7]              // Cancel request: the scan must see the slot
    bt          r8, XUH_Wake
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
    ldc         r10, 0
    stw         r10, sp[SP_REFUSED]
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

    /* The refused slots stay deferred here: XUH_ScanSkip lets them through. */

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
    ldaw        r10, r4[11]
    ldw         r10, r10[7]             // Cancel request (word 18)
    bt          r10, XUH_Cancel
XUH_ScanNotCancelled:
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
    or          r3, r3, r9              // Served or not, this is its turn in this tick
    stw         r3, sp[SP_DEFERRED]

    /* A high-bandwidth interval has up to three transactions, and all of
     * them must come before the next start of frame. XUH_HsRescan kept the
     * time for one. If the rest of the tick has no time for the others
     * (word 27), the slot waits for its next interval: it is not started
     * and then cut short. This takes four instructions for an endpoint
     * with one transaction. */
    ldaw        r10, r4[11]
    ldaw        r10, r10[11]
    ldw         r10, r10[5]             // Ticks for the transactions after the first (word 27)
    bf          r10, XUH_ScanFound
    ldw         r8, sp[SP_NEXT_TIME]
    gettime     r11
    sub         r8, r8, r11
    sub         r8, r8, r10
    ldc         r10, HS_RESERVE_TICKS
    sub         r8, r8, r10
    ldw         r10, dp[xuh_scanExtraTicks]
    sub         r8, r8, r10
    ashr        r8, r8, 32
    bt          r8, XUH_ScanSkip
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

    /* A complete scan found no slot ready and no timed transfer to arm. Let
     * the refused slots try again now, when their time has come, and not
     * before such a scan. A timed transfer is armed only here, so a slot
     * that is tried again while one waits can take its time, which gives
     * XFER_MISSED. Without the retry time a refused slot stayed deferred
     * for the tick, and the timed transfer was armed: this keeps that, for
     * each order of the slots in the scan. The other slots also get their
     * turn before a slot that was refused. This takes two instructions when
     * no slot is refused. r3: the deferred slots. */
    ldw         r10, sp[SP_REFUSED]
    bf          r10, XUH_ScanSleep
    gettime     r11
    ldw         r6, sp[SP_RETRY_TIME]
    sub         r6, r11, r6
    ashr        r6, r6, 32
    bt          r6, XUH_ScanSleepRetry  // Not yet
    andnot      r3, r10
    stw         r3, sp[SP_DEFERRED]
    ldc         r10, 0
    stw         r10, sp[SP_REFUSED]
    bu          XUH_HsRescan            // Is there time in this tick?

    /* Refused slots wait for their retry time. Scan again at that time, if
     * it comes before the usual time: a retry that is due must not wait for
     * the rest of the sleep, which can take it past the last time for a
     * transaction in this tick. r11: the time now. */
XUH_ScanSleepRetry:
    ldw         r6, sp[SP_RETRY_TIME]
    ldc         r7, HS_RESCAN_TICKS
    add         r7, r11, r7
    sub         r10, r6, r7
    ashr        r10, r10, 32
    bt          r10, XUH_ScanSleepUntil // The retry time is the sooner one
    mov         r6, r7
    bu          XUH_ScanSleepUntil

    /* A client may still be preparing its next packet. The admission
     * check above leaves more than a scan and this delay before the SOF. */
XUH_ScanSleep:
    gettime     r6
    ldc         r7, HS_RESCAN_TICKS
    add         r6, r6, r7
XUH_ScanSleepUntil:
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

/* The client asked to end this transfer. Only the scan does it, between
 * transactions, so a transfer is never taken away in the middle of one: it
 * has its normal result if it completes first. That includes a split
 * transaction that the hub has accepted: the scan makes its complete-split
 * first. At full speed this is the slot's turn in the tick. */
XUH_Cancel:
    ldaw        r10, r4[11]
    ldw         r10, r10[10]            // Split state (word 21)
    bt          r10, XUH_ScanNotCancelled   // The hub has a transaction: get its result first
    stw         r6, sp[SP_SCAN]         // The slot had its turn: start the next scan after it
    clre
    ldc         r9, -XFER_CANCELLED
    neg         r9, r9
    bu          XUH_Complete
XUH_ScanFound:
    stw         r6, sp[SP_SCAN]         // Advance even if the transaction needs a retry
    stw         r9, sp[SP_SLOT_BIT]
    ldaw        r6, r4[11]
    ldw         r6, r6[3]               // IN slot flag (word 14)
    eq          r6, r6, 0               // Fall through to XUH_StartTransaction
