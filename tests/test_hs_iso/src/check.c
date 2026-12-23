#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include "xuh.h"

static uint8_t tx[1024] __attribute__((aligned(4)));
static uint8_t rx[XUH_ISO_IN_BUFFER_BYTES + 4] __attribute__((aligned(4)));

static void expect(const char *what, int result, int expected)
{
    if (result == expected) return;
    printstr("FAIL: ");
    printstr(what);
    printstr(" returned ");
    printint(result);
    printstr(", expected ");
    printintln(expected);
    _Exit(1);
}

static void receive(XUH_Ep ep, int length)
{
    expect("IN", XUH_InTransfer(ep, rx), length);
    for (int i = 0; i < length; ++i)
        expect("payload", rx[i], (uint8_t)(i * 7 + 3));
    expect("guard", rx[XUH_ISO_IN_BUFFER_BYTES], 0xa5);
}

void check_iso(chanend c_out[2], chanend c_in[3])
{
    XUH_Ep control = XUH_InitEp(c_out[0]);
    XUH_Ep out = XUH_InitEp(c_out[1]);
    XUH_InitEp(c_in[0]);
    XUH_Ep in = XUH_InitEp(c_in[1]);
    XUH_Ep feedback = XUH_InitEp(c_in[2]);
    XUH_SetDeviceAddress(5);
    expect("bind OUT", XUH_SetEndpointAddress(out, 2), 0);
    expect("bind IN", XUH_SetEndpointAddress(in, 0x84), 0);
    expect("bind feedback", XUH_SetEndpointAddress(feedback, 0x85), 0);
    for (unsigned i = 0; i < sizeof(tx); ++i) tx[i] = (uint8_t)(i * 7 + 3);
    rx[XUH_ISO_IN_BUFFER_BYTES] = 0xa5;

    /* A bulk packet establishes the speed and advances the slot's data PID. */
    expect("bulk OUT", XUH_OutTransfer(out, tx, 4), 0);
    expect("EP0", XUH_ConfigureIsoEndpoint(control, 64, 1), -1);
    expect("high bandwidth", XUH_ConfigureIsoEndpoint(in, 0x0c00, 1), -1);
    expect("empty endpoint", XUH_ConfigureIsoEndpoint(in, 0, 1), -1);
    expect("interval zero", XUH_ConfigureIsoEndpoint(in, 64, 0), -1);
    expect("interval too large", XUH_ConfigureIsoEndpoint(in, 64, 17), -1);
    expect("ISO OUT", XUH_ConfigureIsoEndpoint(out, 1024, 1), 0);
    expect("ISO IN", XUH_ConfigureIsoEndpoint(in, 1024, 1), 0);
    expect("feedback", XUH_ConfigureIsoEndpoint(feedback, 4, 4), 0);
    expect("oversize OUT", XUH_OutTransfer(out, tx, 1025), XUH_XFER_ERR_SIZE);

    /* Alternate OUT and IN so both can run in the same microframe. */
    static const unsigned sizes[] = {0, 1, 2, 3, 48, 192, 1024};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        expect("OUT", XUH_OutTransfer(out, tx, sizes[i]), 0);
        receive(in, (int)sizes[i]);
    }
    expect("smaller IN", XUH_ConfigureIsoEndpoint(in, 48, 1), 0);
    receive(in, XUH_XFER_ERR_SIZE); /* Above the endpoint limit */
    receive(in, XUH_XFER_ERR_SIZE); /* Above the USB limit and buffer size */
    receive(in, XUH_XFER_ERR_CRC);
    receive(in, XUH_XFER_ERR_CRC);
    receive(in, XUH_XFER_ERR_PROTOCOL); /* DATA1 */
    receive(in, XUH_XFER_ERR_PROTOCOL); /* NAK */
    receive(in, XUH_XFER_ERR_PROTOCOL); /* STALL */
    receive(in, XUH_XFER_ERR_TIMEOUT);
    receive(in, 48);
    receive(feedback, 4);
    receive(feedback, 4);

    /* Rebinding must restore handshakes and toggles. */
    expect("rebind IN", XUH_SetEndpointAddress(in, 0x84), 0);
    expect("rebind OUT", XUH_SetEndpointAddress(out, 2), 0);
    for (unsigned i = 0; i < 2; ++i) {
        receive(in, 4);
        expect("bulk OUT", XUH_OutTransfer(out, tx, 4), 0);
    }
    printstrln("PASS: ISO lengths, errors, feedback and bulk rebind");
    _Exit(0);
}
