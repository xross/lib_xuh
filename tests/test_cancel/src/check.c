/* Transfers that the device peer in tests/test_cancel.py refuses, ended with
 * XUH_CancelTransfer(). A numbered marker packet on another endpoint tells the
 * peer where the client is: see MARKERS there. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>
#include <xcore/hwtimer.h>
#include <xcore/parallel.h>

#include "xuh.h"

#define TICKS_PER_US 100u
#define REFUSED_FOR (300u * TICKS_PER_US) /* Before the cancel request */
#define QUIET_FOR (400u * TICKS_PER_US)   /* After it, before the marker */
/* A cancelled transfer must end within one tick, or two at full speed */
#define CANCEL_LIMIT (400u * TICKS_PER_US)

static uint8_t in_data[68] __attribute__((aligned(4)));
static uint8_t out_data[8] __attribute__((aligned(4)));
static uint8_t marker_data[4] __attribute__((aligned(4)));
static uint8_t iso_data[XUH_ISO_IN_BUFFER_BYTES] __attribute__((aligned(4)));
static hwtimer_t delay_timer;
static XUH_Ep marker_ep;

static void expect(const char *what, int actual, int expected)
{
    if (actual == expected) return;
    printstr("FAIL: ");
    printstr(what);
    printstr(" returned ");
    printint(actual);
    printstr(", expected ");
    printintln(expected);
    _Exit(1);
}

static int collect(XUH_Ep ep)
{
    int result;
    do {
        result = XUH_PollTransfer(ep);
    } while (result == XUH_XFER_PENDING);
    return result;
}

static void marker(unsigned n)
{
    hwtimer_delay(delay_timer, QUIET_FOR);
    marker_data[0] = (uint8_t)n;
    expect("marker", XUH_OutTransfer(marker_ep, marker_data, 1), 0);
}

/* Ask for the cancel after the peer has refused the transfer for a time, and
 * check that the transfer then ends soon. */
static void cancel(XUH_Ep ep, const char *what)
{
    hwtimer_delay(delay_timer, REFUSED_FOR);
    unsigned start = get_reference_time();
    expect(what, XUH_CancelTransfer(ep), 0);
    expect(what, collect(ep), XUH_XFER_ERR_CANCELLED);
    unsigned elapsed = get_reference_time() - start;
    if (elapsed > CANCEL_LIMIT) {
        printstr("FAIL: ");
        printstr(what);
        printstr(" took ");
        printuint(elapsed);
        printstrln(" ticks");
        _Exit(1);
    }
}

static void check_in(const char *what, int result, unsigned seed)
{
    expect(what, result, 4);
    for (unsigned i = 0; i < 4; i++)
        if (in_data[i] != (uint8_t)(seed + i)) expect(what, in_data[i], (int)(seed + i));
}

/* A blocking call in one task, and the cancel request from another */
DECLARE_JOB(blocked_in, (XUH_Ep, int *));
DECLARE_JOB(cancel_later, (XUH_Ep));

void blocked_in(XUH_Ep ep, int *result)
{
    *result = XUH_InTransfer(ep, in_data);
}

void cancel_later(XUH_Ep ep)
{
    hwtimer_delay(delay_timer, REFUSED_FOR);
    expect("cancel of a blocking IN", XUH_CancelTransfer(ep), 0);
}

void check_cancel(chanend c_out[3], chanend c_in[4])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_InitEp(c_out[0]);
    marker_ep = XUH_InitEp(c_out[1]);
    XUH_Ep bulk_out = XUH_InitEp(c_out[2]);
    XUH_InitEp(c_in[0]);
    XUH_Ep bulk_in = XUH_InitEp(c_in[1]);
    XUH_Ep interrupt = XUH_InitEp(c_in[2]);
    XUH_Ep iso = XUH_InitEp(c_in[3]);
    delay_timer = hwtimer_alloc();

    expect("bind", XUH_SetEndpointAddress(marker_ep, 0x02) | XUH_SetEndpointAddress(bulk_out, 0x03) |
           XUH_SetEndpointAddress(bulk_in, 0x84) | XUH_SetEndpointAddress(interrupt, 0x81) |
           XUH_SetEndpointAddress(iso, 0x86), 0);
    XUH_SetDeviceAddress(5);
    expect("cancel with no transfer", XUH_CancelTransfer(bulk_in), XUH_XFER_ERR_INVALID);

    /* The host makes no transaction until the device has recovered from its
     * reset, so it does not end a transfer in that time: wait for it. */
    marker(1);

    /* A transfer that is polled */
    expect("submit IN", XUH_SubmitIn(bulk_in, in_data), 0);
    cancel(bulk_in, "cancel of a polled IN");
    expect("cancel after the result", XUH_CancelTransfer(bulk_in), XUH_XFER_ERR_INVALID);
    marker(2);
    expect("submit IN again", XUH_SubmitIn(bulk_in, in_data), 0);
    check_in("IN after a cancel", collect(bulk_in), 0x40);

    /* A transfer that is waited for: the wait returns the cancelled result */
    int result = 99;
    expect("start IN", XUH_InTransfer_Start(bulk_in, in_data), 0);
    expect("wait for a refused IN", XUH_InTransfer_WaitFor(bulk_in, REFUSED_FOR, &result), 0);
    expect("cancel of a started IN", XUH_CancelTransfer(bulk_in), 0);
    expect("completion of a cancelled IN", XUH_InTransfer_Complete(bulk_in), XUH_XFER_ERR_CANCELLED);
    marker(3);
    check_in("blocking IN after a cancel", XUH_InTransfer(bulk_in, in_data), 0x50);

    /* A slot that sleeps for its service interval of 16 ms */
    int full_speed = XUH_GetDeviceSpeed() == XUH_SPEED_FULL;
    expect("interval", XUH_ConfigureInterruptEndpoint(interrupt, full_speed ? 16 : 8), 0);
    expect("submit interrupt IN", XUH_SubmitIn(interrupt, in_data), 0);
    cancel(interrupt, "cancel of a sleeping IN");
    marker(4);

    /* An OUT packet: it was not transferred, so the data toggle is unchanged */
    for (unsigned i = 0; i < 8; i++) out_data[i] = (uint8_t)(0x60 + i);
    expect("submit OUT", XUH_SubmitOut(bulk_out, out_data, 8), 0);
    cancel(bulk_out, "cancel of an OUT");
    marker(5);
    for (unsigned i = 0; i < 8; i++) out_data[i] = (uint8_t)(0x70 + i);
    expect("OUT after a cancel", XUH_OutTransfer(bulk_out, out_data, 8), 0);

    /* A transfer that completed before the request keeps its result, and
     * the request does not end the next transfer on the slot */
    marker(6);
    expect("submit IN to complete", XUH_SubmitIn(bulk_in, in_data), 0);
    hwtimer_delay(delay_timer, REFUSED_FOR);
    expect("cancel of a completed IN", XUH_CancelTransfer(bulk_in), 0);
    check_in("result of a completed IN", XUH_PollTransfer(bulk_in), 0x80);
    marker(7);
    check_in("IN after a late cancel", XUH_InTransfer(bulk_in, in_data), 0x90);

    result = 99;
    PAR_JOBS(PJOB(blocked_in, (bulk_in, &result)), PJOB(cancel_later, (bulk_in)));
    expect("blocking IN cancelled by another task", result, XUH_XFER_ERR_CANCELLED);
    marker(8);

    /* A timed ISO packet that waits for its tick (high speed only) */
    if (!full_speed) {
        expect("configure ISO", XUH_ConfigureIsoEndpoint(iso, 48, 1), 0);
        expect("submit timed ISO", XUH_SubmitIsoAt(iso, iso_data, 0, XUH_GetNextTick() + 4096, 2000), 0);
        cancel(iso, "cancel of a timed ISO IN");
    }
    marker(9);

    hwtimer_free(delay_timer);
    printstrln("PASS: transfers cancelled");
    _Exit(0);
}
