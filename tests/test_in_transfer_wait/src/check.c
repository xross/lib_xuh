/* IN transfers started and waited for separately, against the device peer in
 * tests/test_in_transfer_wait.py, whose answers must match the order here. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <print.h>
#include <xccompat.h>

#include "xuh.h"

#define TICKS_PER_US 100u
/* The peer NAKs at least six tokens, 125 us apart, before each answer */
#define SHORT_WAIT (300u * TICKS_PER_US)
#define LONG_WAIT (10000u * TICKS_PER_US)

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

    /* One transfer: a wait that times out leaves it armed for the next */
    XUH_InTransfer_Start(a, buffer_a);
    if (XUH_InTransfer_WaitFor(a, SHORT_WAIT, &result)) fail("early completion", result);
    if (!XUH_InTransfer_WaitFor(a, LONG_WAIT, &result)) fail("no completion", 0);
    check_data(buffer_a, result, 7, 0x10);

    /* Two transfers: neither, then b, then a, which was armed throughout */
    XUH_InTransfer_Start(a, buffer_a);
    XUH_InTransfer_Start(b, buffer_b);
    if (XUH_InTransfer_WaitForEither(a, b, SHORT_WAIT, &which, &result))
        fail("early completion of", (int)which);
    if (!XUH_InTransfer_WaitForEither(a, b, LONG_WAIT, &which, &result)) fail("no completion", 1);
    if (which != 1) fail("expected b, got", (int)which);
    check_data(buffer_b, result, 18, 0x20);

    XUH_InTransfer_Start(b, buffer_b);
    if (!XUH_InTransfer_WaitForEither(a, b, LONG_WAIT, &which, &result)) fail("no completion", 2);
    if (which != 0) fail("expected a, got", (int)which);
    check_data(buffer_a, result, 5, 0x30);

    /* b is still armed; its error reaches XUH_InTransfer_Complete() */
    result = XUH_InTransfer_Complete(b);
    if (result != XUH_XFER_ERR_STALL) fail("STALL result", result);

    printstrln("PASS: IN transfers waited for with timeouts, singly and in a pair");
    _Exit(0);
}
