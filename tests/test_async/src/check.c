#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include "xuh.h"

static uint8_t setup[8] __attribute__((aligned(4))) = {1, 11, 1, 0, 1, 0, 0, 0};
static uint8_t bulk_data[4] __attribute__((aligned(4))) = {1, 2, 3, 4};
static uint8_t audio_out[48] __attribute__((aligned(4)));
static uint8_t audio_in[XUH_ISO_IN_BUFFER_BYTES] __attribute__((aligned(4)));
static uint8_t feedback[XUH_ISO_IN_BUFFER_BYTES] __attribute__((aligned(4)));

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

void check_async(chanend c_out[3], chanend c_in[3])
{
    XUH_Ep control_out = XUH_InitEp(c_out[0]);
    XUH_Ep out = XUH_InitEp(c_out[1]);
    XUH_Ep bulk = XUH_InitEp(c_out[2]);
    XUH_Ep control_in = XUH_InitEp(c_in[0]);
    XUH_Ep in = XUH_InitEp(c_in[1]);
    XUH_Ep fb = XUH_InitEp(c_in[2]);
    XUH_SetDeviceAddress(5);
    expect("bind OUT", XUH_SetEndpointAddress(out, 2), 0);
    expect("bind bulk", XUH_SetEndpointAddress(bulk, 3), 0);
    expect("bind IN", XUH_SetEndpointAddress(in, 0x84), 0);
    expect("bind feedback", XUH_SetEndpointAddress(fb, 0x85), 0);

    expect("idle", XUH_PollTransfer(out), XUH_XFER_ERR_INVALID);
    expect("wrong direction", XUH_SubmitIn(out, audio_in), XUH_XFER_ERR_INVALID);
    expect("unaligned", XUH_SubmitIn(in, audio_in + 1), XUH_XFER_ERR_INVALID);
    expect("SETUP", XUH_SubmitSetup(control_out, setup), 0);
    expect("before reset", XUH_PollTransfer(control_out), XUH_XFER_PENDING);
    expect("duplicate SETUP", XUH_SubmitSetup(control_out, setup), XUH_XFER_ERR_BUSY);
    expect("SETUP result", collect(control_out), 0);
    expect("status IN", XUH_SubmitIn(control_in, audio_in), 0);
    expect("status ZLP", collect(control_in), 0);
    expect("second poll", XUH_PollTransfer(control_in), XUH_XFER_ERR_INVALID);

    expect("configure OUT", XUH_ConfigureIsoEndpoint(out, 48, 1), 0);
    expect("configure IN", XUH_ConfigureIsoEndpoint(in, 48, 1), 0);
    expect("configure feedback", XUH_ConfigureIsoEndpoint(fb, 4, 4), 0);
    expect("oversize", XUH_SubmitOut(out, audio_out, 49), XUH_XFER_ERR_SIZE);
    expect("bulk", XUH_SubmitOut(bulk, bulk_data, 4), 0);
    for (unsigned tick = 0; tick < 10; ++tick) {
        audio_out[0] = (uint8_t)tick;
        expect("submit OUT", XUH_SubmitOut(out, audio_out, 48), 0);
        expect("submit IN", XUH_SubmitIn(in, audio_in), 0);
        // The next pair is queued before its SOF. Let tick zero finish
        // before arming feedback, so its first eligible tick is eight.
        if (tick == 2) {
            expect("submit feedback", XUH_SubmitIn(fb, feedback), 0);
            expect("reconfigure", XUH_ConfigureIsoEndpoint(fb, 8, 1), -1);
        }
        if (tick >= 2 && tick < 8)
            expect("early feedback", XUH_PollTransfer(fb), XUH_XFER_PENDING);
        expect("IN", collect(in), tick == 4 ? XUH_XFER_ERR_CRC : 48);
        expect("IN tick", (int)XUH_GetTransferTick(in), (int)tick);
        if (tick != 4)
            for (unsigned i = 0; i < 48; ++i) expect("sample", audio_in[i], (int)(tick + i));
        expect("OUT", collect(out), 0);
        expect("OUT tick", (int)XUH_GetTransferTick(out), (int)tick);
        if (tick == 8) {
            expect("feedback", collect(fb), 4);
            expect("feedback tick", (int)XUH_GetTransferTick(fb), 8);
            expect("feedback value", feedback[2], 6);
        }
    }

    // Leave the bulk result unread across eight audio microframes.
    expect("unread async", XUH_SubmitOut(bulk, audio_out, 48), XUH_XFER_ERR_BUSY);
    expect("unread blocking", XUH_OutTransfer(bulk, audio_out, 48), XUH_XFER_ERR_BUSY);
    expect("unread rebind", XUH_SetEndpointAddress(bulk, 6), -1);
    expect("bulk ACK", XUH_PollTransfer(bulk), 0);
    expect("bulk retry tick", (int)XUH_GetTransferTick(bulk), 1);
    expect("bulk DATA1", XUH_OutTransfer(bulk, bulk_data, 4), 0);
    unsigned first = XUH_GetNextTick() + 1;
    expect("timed bulk", XUH_SubmitIsoAt(bulk, audio_out, 48, first, 2000), XUH_XFER_ERR_INVALID);
    expect("bad phase", XUH_SubmitIsoAt(fb, feedback, 0, first | 1, 2000), XUH_XFER_ERR_INVALID);
    expect("too late", XUH_SubmitIsoAt(in, audio_in, 0, first, 11205), XUH_XFER_ERR_INVALID);
    expect("expired", XUH_SubmitIsoAt(out, audio_out, 48, first - 3, 2000), 0);
    expect("miss", collect(out), XUH_XFER_ERR_MISSED);
    expect("short lead", XUH_SubmitIsoAt(in, audio_in, 0, first - 1, 300), 0);
    expect("arm miss", collect(in), XUH_XFER_ERR_MISSED);
    expect("arm tick", (int)XUH_GetTransferTick(in), (int)first - 1);
    for (unsigned i = 0; i < 2; ++i) {
        unsigned tick = first + i;
        expect("timed OUT", XUH_SubmitIsoAt(out, audio_out, 48, tick, i ? 2000 : 6000), 0);
        expect("timed IN", XUH_SubmitIsoAt(in, audio_in, 0, tick, i ? 11204 : 2000), 0);
        expect("timed busy", XUH_SubmitIsoAt(in, audio_in, 0, tick, 3000), XUH_XFER_ERR_BUSY);
        expect("timed IN result", collect(in), 48);
        expect("timed OUT result", collect(out), 0);
        expect("timed IN tick", (int)XUH_GetTransferTick(in), (int)tick);
        expect("timed OUT tick", (int)XUH_GetTransferTick(out), (int)tick);
    }

    /* A bulk packet of 512 bytes that the peer refuses each time, and two
     * timed packets 8 us apart in one microframe. The bulk packet takes
     * 10 us: the host must not try it again between the two timed packets,
     * or the second one has no time left. */
    static uint8_t refused_bulk[512] __attribute__((aligned(4)));
    for (unsigned i = 0; i < sizeof(refused_bulk); ++i)
    {
        refused_bulk[i] = (uint8_t)i;
    }
    unsigned mixed = XUH_GetNextTick() + 2;
    expect("bulk for the peer to refuse", XUH_SubmitOut(bulk, refused_bulk, sizeof(refused_bulk)), 0);
    expect("timed OUT with a refused bulk", XUH_SubmitIsoAt(out, audio_out, 48, mixed, 3000), 0);
    expect("timed IN with a refused bulk", XUH_SubmitIsoAt(in, audio_in, 0, mixed, 3800), 0);
    expect("timed OUT result with a refused bulk", collect(out), 0);
    expect("timed IN result with a refused bulk", collect(in), 48);
    expect("timed IN tick with a refused bulk", (int)XUH_GetTransferTick(in), (int)mixed);
    expect("refused bulk result", collect(bulk), 0);
    printstrln("PASS: asynchronous transfers and service ticks");
    _Exit(0);
}
