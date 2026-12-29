/* IN transfers started and waited for separately, against the device peer in
 * tests/test_in_transfer_wait.py, whose answers must match the order here. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <print.h>
#include <xccompat.h>
#include <xcore/hwtimer.h>

#include "xuh.h"

#define TICKS_PER_US 100u
/* The peer NAKs at least six tokens, 125 us apart, before each answer */
#define SHORT_WAIT (300u * TICKS_PER_US)
#define LONG_WAIT (10000u * TICKS_PER_US)
/* By then the peer has given its next answer */
#define ANSWERED (3000u * TICKS_PER_US)

static uint8_t buffer_a[68] __attribute__((aligned(4)));
static uint8_t buffer_b[68] __attribute__((aligned(4)));

static void fail(const char *what, int value)
{
    printstr("FAIL: ");
    printstr(what);
    printstr(" ");
    printintln(value);
    _Exit(1);
}

/* A wait that timed out must have taken its time, and little more */
static void check_waited(unsigned start, unsigned ticks)
{
    unsigned elapsed = get_reference_time() - start;
    if (elapsed < ticks || elapsed > ticks + 20u * TICKS_PER_US) fail("wait in ticks", (int)elapsed);
}

/* Without a timer, so that this has no effect on the waits under test */
static void delay(unsigned ticks)
{
    unsigned start = get_reference_time();
    while (get_reference_time() - start < ticks);
}

static void check_data(const uint8_t *data, int result, int length, unsigned seed)
{
    if (result != length) fail("length", result);
    for (int i = 0; i < length; i++)
        if (data[i] != (uint8_t)(seed + (unsigned)i * 7)) fail("data at", i);
}

void check_in_transfer_wait(chanend c_out[1], chanend c_in[3])
{
    unsigned which = 99;
    int result = 99;

    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_InitEp(c_out[0]);
    XUH_InitEp(c_in[0]);
    XUH_Ep a = XUH_InitEp(c_in[1]);
    XUH_Ep b = XUH_InitEp(c_in[2]);
    if (XUH_SetEndpointAddress(a, 0x84) || XUH_SetEndpointAddress(b, 0x83)) fail("bind", 0);
    XUH_SetDeviceAddress(5);

    /* Nothing started yet */
    if (XUH_InTransfer_Complete(a) != XUH_XFER_ERR_INVALID) fail("complete with no transfer", 0);
    if (!XUH_InTransfer_WaitFor(a, SHORT_WAIT, &result) || result != XUH_XFER_ERR_INVALID)
        fail("wait with no transfer", result);

    /* One transfer: a wait that times out leaves it active for the next */
    if (XUH_InTransfer_Start(a, buffer_a)) fail("start", 0);
    if (XUH_InTransfer_Start(a, buffer_a) != XUH_XFER_ERR_BUSY) fail("second start", 0);
    if (XUH_PollTransfer(a) != XUH_XFER_ERR_INVALID) fail("poll of a started transfer", 0);
    unsigned start = get_reference_time();
    if (XUH_InTransfer_WaitFor(a, SHORT_WAIT, &result)) fail("early completion", result);
    check_waited(start, SHORT_WAIT);
    if (!XUH_InTransfer_WaitFor(a, LONG_WAIT, &result)) fail("no completion", 0);
    check_data(buffer_a, result, 7, 0x10);

    /* Two transfers: one not started, then neither, then b, then a, which
     * was active throughout */
    if (XUH_InTransfer_Start(a, buffer_a)) fail("start", 1);
    if (!XUH_InTransfer_WaitForEither(a, b, SHORT_WAIT, &which, &result) || which != 1 ||
        result != XUH_XFER_ERR_INVALID)
        fail("wait with one transfer not started", result);
    if (XUH_InTransfer_Start(b, buffer_b)) fail("start", 2);
    start = get_reference_time();
    if (XUH_InTransfer_WaitForEither(a, b, SHORT_WAIT, &which, &result))
        fail("early completion of", (int)which);
    check_waited(start, SHORT_WAIT);
    if (!XUH_InTransfer_WaitForEither(a, b, LONG_WAIT, &which, &result)) fail("no completion", 1);
    if (which != 1) fail("expected b, got", (int)which);
    check_data(buffer_b, result, 18, 0x20);

    /* A wait of 0 ticks must find a result that is already there */
    if (XUH_InTransfer_Start(b, buffer_b)) fail("start", 3);
    delay(ANSWERED);
    if (!XUH_InTransfer_WaitForEither(a, b, 0, &which, &result)) fail("no completion", 2);
    if (which != 0) fail("expected a, got", (int)which);
    check_data(buffer_a, result, 5, 0x30);

    /* b is still active; its error reaches XUH_InTransfer_Complete() */
    result = XUH_InTransfer_Complete(b);
    if (result != XUH_XFER_ERR_STALL) fail("STALL result", result);

    if (XUH_InTransfer_Start(a, buffer_a)) fail("start", 4);
    delay(ANSWERED);
    if (!XUH_InTransfer_WaitFor(a, 0, &result)) fail("no completion", 3);
    check_data(buffer_a, result, 9, 0x40);

    printstrln("PASS: IN transfers waited for with timeouts, singly and in a pair");
    _Exit(0);
}
