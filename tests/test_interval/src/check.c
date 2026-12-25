/* An interrupt IN slot with a service interval, and bulk OUT transfers while
 * the device peer in tests/test_interval.py answers the interrupt IN with NAK. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>
#include <xcore/hwtimer.h>

#include "xuh.h"

/* As in test_interval.py. bInterval 4 is 8 microframes at high speed, and
 * bInterval 3 is 2 frames (16 ticks) at full speed. */
#define HS_INTERVAL 4
#define FS_INTERVAL 3
#define HS_PERIOD 8
#define FS_PERIOD 16
#define BULK_PACKETS 8
#define TICK 12500u /* 125 us of the 100 MHz reference clock */

static uint8_t in_data[68] __attribute__((aligned(4)));
static uint8_t out_data[8] __attribute__((aligned(4)));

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

static void bulk_out(XUH_Ep ep, unsigned n)
{
    for (unsigned i = 0; i < 8; i++) out_data[i] = (uint8_t)(n * 16 + i);
    expect("bulk OUT", XUH_OutTransfer(ep, out_data, 8), 0);
}

static void interrupt_in(XUH_Ep ep, unsigned seed)
{
    int result;
    do {
        result = XUH_PollTransfer(ep);
    } while (result == XUH_XFER_PENDING);
    expect("interrupt IN", result, 4);
    for (unsigned i = 0; i < 4; i++)
        if (in_data[i] != (uint8_t)(seed + i)) expect("interrupt IN data", in_data[i], (int)(seed + i));
}

void check_interval(chanend c_out[2], chanend c_in[2])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_InitEp(c_out[0]);
    XUH_Ep bulk = XUH_InitEp(c_out[1]);
    XUH_Ep control_in = XUH_InitEp(c_in[0]);
    XUH_Ep interrupt = XUH_InitEp(c_in[1]);
    hwtimer_t timer = hwtimer_alloc();

    expect("bind bulk", XUH_SetEndpointAddress(bulk, 0x02), 0);
    expect("bind interrupt", XUH_SetEndpointAddress(interrupt, 0x81), 0);
    XUH_SetDeviceAddress(5);
    expect("interval before the reset", XUH_ConfigureInterruptEndpoint(interrupt, 4), -1);

    /* The speed is known when a transfer has completed. */
    bulk_out(bulk, 0);
    int full_speed = XUH_GetDeviceSpeed() == XUH_SPEED_FULL;
    expect("interval 0", XUH_ConfigureInterruptEndpoint(interrupt, 0), -1);
    expect("interval too long", XUH_ConfigureInterruptEndpoint(interrupt, full_speed ? 256 : 17), -1);
    expect("interval of a control slot", XUH_ConfigureInterruptEndpoint(control_in, 4), -1);
    expect("interval", XUH_ConfigureInterruptEndpoint(interrupt, full_speed ? FS_INTERVAL : HS_INTERVAL), 0);

    /* The peer refuses the interrupt IN three times. Bulk packets go out
     * meanwhile, spread over the time that takes. */
    expect("submit interrupt IN", XUH_SubmitIn(interrupt, in_data), 0);
    for (unsigned n = 1; n <= BULK_PACKETS; n++) {
        hwtimer_delay(timer, full_speed ? 100000 : 50000);
        bulk_out(bulk, n);
    }
    interrupt_in(interrupt, 0x40);

    /* A new transfer does not wait for the interval. Submit it in the middle
     * of one: the result must be there sooner than the start of the next. */
    unsigned period = full_speed ? FS_PERIOD : HS_PERIOD;
    while (((XUH_GetNextTick() - 1) & (period - 1)) != period / 2) {}
    unsigned start = get_reference_time();
    expect("submit interrupt IN again", XUH_SubmitIn(interrupt, in_data), 0);
    interrupt_in(interrupt, 0x50);
    unsigned elapsed = get_reference_time() - start;
    if (elapsed > 3 * TICK) expect("ticks to a new interrupt IN", (int)elapsed, 3 * TICK);

    /* Bound again, the slot has no interval: the peer sees a try in each tick. */
    expect("bind interrupt again", XUH_SetEndpointAddress(interrupt, 0x81), 0);
    expect("submit without an interval", XUH_SubmitIn(interrupt, in_data), 0);
    interrupt_in(interrupt, 0x60);

    hwtimer_free(timer);
    printstrln("PASS: interrupt IN at its service interval");
    _Exit(0);
}
