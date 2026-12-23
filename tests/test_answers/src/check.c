/* One transfer for each answer a device can give, at the speed of the device
 * peer in tests/test_answers.py, whose script must match the order here. After
 * each error a good transfer shows that the transport has recovered. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>

#include "xuh.h"

static uint8_t buffer[68] __attribute__((aligned(4)));

static void fail(const char *what, int value)
{
    printstr("FAIL: ");
    printstr(what);
    printstr(" ");
    printintln(value);
    _Exit(1);
}

static void in(XUH_Ep ep, const char *what, int expected, unsigned seed)
{
    int result = XUH_InTransfer(ep, buffer);
    if (result != expected) fail(what, result);
    for (int i = 0; i < expected; i++)
        if (buffer[i] != (uint8_t)(seed + (unsigned)i * 7)) fail(what, 1000 + i);
}

static void out(XUH_Ep ep, const char *what, int expected, unsigned length, unsigned seed)
{
    for (unsigned i = 0; i < length; i++) buffer[i] = (uint8_t)(seed + i * 7);
    int result = XUH_OutTransfer(ep, buffer, length);
    if (result != expected) fail(what, result);
    for (unsigned i = 0; i < length; i++)
        if (buffer[i] != (uint8_t)(seed + i * 7)) fail(what, 1000 + (int)i);
}

void check_answers(chanend c_out[2], chanend c_in[2])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_Ep control_out = XUH_InitEp(c_out[0]);
    XUH_Ep bulk_out = XUH_InitEp(c_out[1]);
    XUH_Ep control_in = XUH_InitEp(c_in[0]);
    XUH_Ep bulk_in = XUH_InitEp(c_in[1]);
    if (XUH_SetEndpointAddress(bulk_in, 0x84) || XUH_SetEndpointAddress(bulk_out, 0x02))
        fail("bind", 0);
    XUH_SetDeviceAddress(5);

    in(bulk_in, "IN of 0 bytes", 0, 0);
    in(bulk_in, "IN of 2 bytes after a NAK", 2, 0x10);     /* One word with its CRC */
    in(bulk_in, "IN after a repeated packet", 18, 0x20);
    in(bulk_in, "IN after a bad CRC", 6, 0x30);
    in(bulk_in, "IN after a bad CRC, whole words", 6, 0x38);
    in(bulk_in, "IN answered STALL", XUH_XFER_ERR_STALL, 0);
    in(bulk_in, "IN after a STALL", 5, 0x40);
    in(bulk_in, "IN not answered", XUH_XFER_ERR_TIMEOUT, 0);
    in(bulk_in, "IN after a timeout", 9, 0x50);
    in(bulk_in, "IN answered ACK", XUH_XFER_ERR_PROTOCOL, 0);
    in(bulk_in, "IN after an unexpected handshake", 7, 0x60);

    out(bulk_out, "OUT after a NAK", 0, 9, 0x70);
    out(bulk_out, "OUT answered STALL", XUH_XFER_ERR_STALL, 6, 0x80);
    out(bulk_out, "OUT after a STALL", 0, 6, 0x80);
    out(bulk_out, "OUT not answered", XUH_XFER_ERR_TIMEOUT, 3, 0x90);
    out(bulk_out, "OUT after a timeout", 0, 3, 0x90);
    out(bulk_out, "OUT answered with a data packet", XUH_XFER_ERR_PROTOCOL, 8, 0xa0);
    out(bulk_out, "OUT after an unexpected packet", 0, 8, 0xa0);
    out(bulk_out, "OUT answered NYET", 0, 4, 0xb0);
    out(bulk_out, "OUT after a NYET", 0, 5, 0xc0);

    /* The data toggle is not checked on the control endpoint */
    in(control_in, "control IN with DATA1", 8, 0xd0);
    in(control_in, "control IN with DATA1 again", 8, 0xe0);
    out(control_out, "control OUT", 0, 0, 0);

    printstr("PASS: every answer, at ");
    printstrln(XUH_GetDeviceSpeed() == XUH_SPEED_FULL ? "full-speed" : "high-speed");
    _Exit(0);
}
