#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xcore/hwtimer.h>
#include "xuh.h"
#include "cases.h"

/* wMaxPacketSize of the endpoints: bits 12 and 11 have the number of
 * transactions after the first */
#define THREE (2u << 11 | SIZE_THREE)
#define TWO   (1u << 11 | SIZE_TWO)
#define ODD   (1u << 11 | SIZE_ODD)

#define GUARD XUH_ISO_IN_BUFFER_BYTES_FOR(THREE)

static uint8_t tx[3 * 1024] __attribute__((aligned(4)));
static uint8_t rx[GUARD + 4] __attribute__((aligned(4)));

static void expect(const char *what, int result, int expected)
{
    if (result == expected)
    {
        return;
    }
    printstr("FAIL: ");
    printstr(what);
    printstr(" returned ");
    printint(result);
    printstr(", expected ");
    printintln(expected);
    _Exit(1);
}

/* The data does not repeat after 256 bytes, so a transaction that is at the
 * wrong place in the buffer is seen. test_hs_iso_hbw.py has the same. */
static uint8_t pattern(unsigned i)
{
    return (uint8_t)(i * 7 + (i >> 8) * 13 + 3);
}

static void send_all(XUH_Ep ep, const unsigned lengths[], unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
    {
        expect("OUT", XUH_OutTransfer(ep, tx, lengths[i]), 0);
    }
}

static void check_received(int result, int expected)
{
    expect("IN", result, expected);
    for (int i = 0; i < expected; ++i)
    {
        expect("payload", rx[i], pattern((unsigned)i));
    }
    expect("guard", rx[GUARD], 0xa5);
}

static void receive(XUH_Ep ep, int expected)
{
    check_received(XUH_InTransfer(ep, rx), expected);
}

static int wait_for(XUH_Ep ep)
{
    int result;
    do
    {
        result = XUH_PollTransfer(ep);
    } while (result == XUH_XFER_PENDING);
    return result;
}

void check_iso(chanend c_out[2], chanend c_in[2])
{
    XUH_InitEp(c_out[0]);
    XUH_Ep out = XUH_InitEp(c_out[1]);
    XUH_InitEp(c_in[0]);
    XUH_Ep in = XUH_InitEp(c_in[1]);
    XUH_SetDeviceAddress(5);
    expect("bind OUT", XUH_SetEndpointAddress(out, 2), 0);
    expect("bind IN", XUH_SetEndpointAddress(in, 0x84), 0);
    for (unsigned i = 0; i < sizeof(tx); ++i)
    {
        tx[i] = pattern(i);
    }
    rx[GUARD] = 0xa5;

    /* A bulk packet establishes the speed. */
    expect("bulk OUT", XUH_OutTransfer(out, tx, 4), 0);
    expect("three more transactions", XUH_ConfigureIsoEndpoint(in, 3u << 11 | 1024, 1), -1);
    expect("reserved bit", XUH_ConfigureIsoEndpoint(in, 1u << 13 | 1024, 1), -1);
    expect("more than 1024 bytes", XUH_ConfigureIsoEndpoint(in, 1u << 11 | 1025, 1), -1);

    static const unsigned out_three[] = {OUT_THREE}, out_two[] = {OUT_TWO}, out_odd[] = {OUT_ODD};
    expect("OUT, three transactions", XUH_ConfigureIsoEndpoint(out, THREE, 1), 0);
    expect("oversize OUT", XUH_OutTransfer(out, tx, 3 * SIZE_THREE + 1), XUH_XFER_ERR_SIZE);
    send_all(out, out_three, sizeof(out_three) / sizeof(out_three[0]));
    expect("OUT, two transactions", XUH_ConfigureIsoEndpoint(out, TWO, 1), 0);
    expect("oversize OUT", XUH_OutTransfer(out, tx, 2 * SIZE_TWO + 1), XUH_XFER_ERR_SIZE);
    send_all(out, out_two, sizeof(out_two) / sizeof(out_two[0]));
    /* Each transaction but the last has a whole number of words */
    expect("OUT, size not in words", XUH_ConfigureIsoEndpoint(out, ODD, 1), 0);
    expect("oversize OUT", XUH_OutTransfer(out, tx, (SIZE_ODD & ~3u) + SIZE_ODD + 1), XUH_XFER_ERR_SIZE);
    send_all(out, out_odd, sizeof(out_odd) / sizeof(out_odd[0]));

    /* The results of IN_THREE and IN_TWO in test_hs_iso_hbw.py */
    static const int in_three[] =
    {
        0, 1024, 1024, 1025, 2048, 2051, 3072, 518, 6, 2047, 4,
        XUH_XFER_ERR_PROTOCOL, XUH_XFER_ERR_PROTOCOL, XUH_XFER_ERR_PROTOCOL, XUH_XFER_ERR_PROTOCOL,
        XUH_XFER_ERR_TIMEOUT, XUH_XFER_ERR_CRC, XUH_XFER_ERR_CRC, 3072
    };
    static const int in_two[] =
    {
        XUH_XFER_ERR_PROTOCOL, XUH_XFER_ERR_SIZE, XUH_XFER_ERR_SIZE, 2 * SIZE_TWO
    };
    expect("IN, three transactions", XUH_ConfigureIsoEndpoint(in, THREE, 1), 0);
    for (unsigned i = 0; i < sizeof(in_three) / sizeof(in_three[0]); ++i)
    {
        receive(in, in_three[i]);
    }
    expect("IN, two transactions", XUH_ConfigureIsoEndpoint(in, TWO, 1), 0);
    for (unsigned i = 0; i < sizeof(in_two) / sizeof(in_two[0]); ++i)
    {
        receive(in, in_two[i]);
    }

    /* Timed intervals. The latest offset leaves the time for all the
     * transactions of the interval. */
    expect("OUT, two transactions", XUH_ConfigureIsoEndpoint(out, TWO, 1), 0);
    unsigned tick = XUH_GetNextTick() + 2;
    expect("timed OUT, too late", XUH_SubmitIsoAt(out, tx, 2 * SIZE_TWO, tick, TIMED_OUT_LATEST + 1),
           XUH_XFER_ERR_INVALID);
    expect("timed OUT", XUH_SubmitIsoAt(out, tx, 2 * SIZE_TWO, tick, TIMED_OUT_LATEST), 0);
    expect("timed OUT result", wait_for(out), 0);
    expect("IN, three transactions", XUH_ConfigureIsoEndpoint(in, THREE, 1), 0);
    tick = XUH_GetNextTick() + 2;
    expect("timed IN, too late", XUH_SubmitIsoAt(in, rx, 0, tick, TIMED_IN_LATEST + 1),
           XUH_XFER_ERR_INVALID);
    expect("timed IN", XUH_SubmitIsoAt(in, rx, 0, tick, TIMED_IN_LATEST), 0);
    check_received(wait_for(in), 3 * SIZE_THREE);

    /* Intervals that are not timed, asked for at each time in a microframe.
     * The host must not start one that it cannot complete before the next
     * start of frame. */
    hwtimer_t timer = hwtimer_alloc();
    for (unsigned i = 0; i < SWEEP; ++i)
    {
        hwtimer_delay(timer, SWEEP_FIRST_TICKS + i * SWEEP_STEP_TICKS);
        receive(in, 3 * SIZE_THREE);
    }
    hwtimer_free(timer);
    printstrln("PASS: ISO intervals of one to three transactions");
    _Exit(0);
}
