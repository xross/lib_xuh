/* Split transactions to an interrupt IN endpoint of a full-speed device
 * behind a high-speed hub. The device peer in tests/test_split_interrupt.py
 * has the hub at address 3, the full-speed device at address 9 on port 2 of
 * the hub, and a high-speed device at address 5. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>
#include <xcore/hwtimer.h>

#include "xuh.h"

#define HUB 3
#define HUB_PORT 2
#define FULL_SPEED_DEVICE 9
#define HIGH_SPEED_DEVICE 5

/* Vendor requests of the peer: see tests/support/usb_bus.py */
#define VENDOR_IN 0xc0
#define VENDOR_OUT 0x40
#define REQUEST_PATTERN 1
#define REQUEST_QUEUE 4
#define REQUEST_MODEL 6
#define REQUEST_DONE 0xff

/* REQUEST_MODEL values of this test: see control_complete() in the peer */
#define MODEL_INTERVAL_4 4
#define MODEL_STALL 0x100
#define MODEL_START_AGAIN 0x300

#define MS 100000u /* Reference clock ticks */

static uint8_t buffer[72] __attribute__((aligned(4)));
static uint8_t data[72] __attribute__((aligned(4)));
static hwtimer_t delay_timer;

/* Of the I/O loop: the number of SOFs, and the time that the scheduler keeps
 * free at the end of each tick */
extern unsigned sofCounter, xuh_scanExtraTicks;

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

static void setup(XUH_Ep out, const char *what, unsigned type, unsigned request, unsigned value,
                  unsigned length)
{
    const uint8_t packet[8] = {(uint8_t)type, (uint8_t)request, (uint8_t)value, (uint8_t)(value >> 8),
                               0, 0, (uint8_t)length, 0};
    for (unsigned i = 0; i < 8; i++) buffer[i] = packet[i];
    expect(what, XUH_SetupTransfer(out, buffer), 0);
}

/* A control request with no data */
static void request(XUH_Ep out, XUH_Ep in, const char *what, unsigned code, unsigned value)
{
    setup(out, what, VENDOR_OUT, code, value, 0);
    expect(what, XUH_InTransfer(in, buffer), 0);
}

/* Give the peer a packet of `length` bytes, which count up from `seed`, for
 * its interrupt endpoint */
static void queue(XUH_Ep out, XUH_Ep in, unsigned seed, unsigned length)
{
    setup(out, "queue a packet", VENDOR_OUT, REQUEST_QUEUE, 1, length);
    for (unsigned i = 0; i < length; i++) buffer[i] = (uint8_t)(seed + i);
    expect("queue a packet", XUH_OutTransfer(out, buffer, length), 0);
    expect("queue a packet", XUH_InTransfer(in, buffer), 0);
}

static void check_data(const char *what, int result, unsigned length, unsigned seed)
{
    expect(what, result, (int)length);
    for (unsigned i = 0; i < length; i++)
        if (data[i] != (uint8_t)(seed + i)) expect(what, data[i], (uint8_t)(seed + i));
}

static int collect(XUH_Ep ep)
{
    int result;
    do {
        result = XUH_PollTransfer(ep);
    } while (result == XUH_XFER_PENDING);
    return result;
}

/* The tick of the I/O loop. Microframe 0 of a frame is a multiple of 8. */
static unsigned tick(void)
{
    return *(volatile unsigned *)&sofCounter - 1;
}

/* Submit a transfer to the interrupt slot, which has an interval of 1 frame,
 * and give no slot a turn in the `ticks` ticks after the one with the
 * start-split: as when other slots fill those ticks. The scheduler starts
 * no transaction when less time than xuh_scanExtraTicks is left in the tick. */
static void submit_and_starve(XUH_Ep ep, unsigned ticks)
{
    volatile unsigned *extra = &xuh_scanExtraTicks;
    unsigned normal = *extra, start;

    /* Submit in the middle of a frame: the start-split is at the start of
     * the next one */
    while ((tick() & 7) != 2)
    {
    }
    expect("submit", XUH_SubmitIn(ep, data), 0);
    while ((tick() & 7) != 0)
    {
    }
    start = tick();
    hwtimer_delay(delay_timer, 6000); /* 60 us: the start-split is on the bus */
    *extra = normal + MS;
    while (tick() != start + ticks)
    {
    }
    hwtimer_delay(delay_timer, 6000); /* The scheduler has refused this tick */
    *extra = normal;
}

void check_split_interrupt(chanend c_out[2], chanend c_in[3])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_Ep default_out = XUH_InitEp(c_out[0]);
    XUH_Ep control_out = XUH_InitEp(c_out[1]);
    XUH_Ep default_in = XUH_InitEp(c_in[0]);
    XUH_Ep control_in = XUH_InitEp(c_in[1]);
    XUH_Ep interrupt = XUH_InitEp(c_in[2]);
    delay_timer = hwtimer_alloc();

    /* The bus speed is known when a transfer has completed */
    XUH_SetDeviceAddress(HIGH_SPEED_DEVICE);
    setup(default_out, "first request", VENDOR_IN, REQUEST_PATTERN, 0x10, 4);
    expect("first request", XUH_InTransfer(default_in, buffer), 4);
    expect("first request", XUH_OutTransfer(default_out, buffer, 0), 0);

    expect("bind control OUT", XUH_BindSlot(control_out, FULL_SPEED_DEVICE, 0x00), 0);
    expect("bind control IN", XUH_BindSlot(control_in, FULL_SPEED_DEVICE, 0x80), 0);
    expect("bind interrupt", XUH_BindSlot(interrupt, FULL_SPEED_DEVICE, 0x81), 0);
    expect("split control OUT", XUH_ConfigureSplit(control_out, HUB, HUB_PORT), 0);
    expect("split control IN", XUH_ConfigureSplit(control_in, HUB, HUB_PORT), 0);
    expect("split interrupt", XUH_ConfigureSplit(interrupt, HUB, HUB_PORT), 0);
    expect("interval 0", XUH_ConfigureInterruptEndpoint(interrupt, 0), -1);
    expect("interval 256", XUH_ConfigureInterruptEndpoint(interrupt, 256), -1);
    expect("interval of 1 frame", XUH_ConfigureInterruptEndpoint(interrupt, 1), 0);
    expect("split of a slot with an interval", XUH_ConfigureSplit(interrupt, HUB, HUB_PORT), -1);

    /* The peer has nine packets. The hub gives the second and the third in
     * two parts (5 + 8 and 8 + 3 bytes), has the fourth late, and does not
     * see the first start-split for the fifth. The last four are in two
     * parts, with a part that ends at a word boundary when its CRC is
     * included. */
    check_data("interrupt IN", XUH_InTransfer(interrupt, data), 5, 0x10);
    check_data("interrupt IN in two parts, 5 + 8", XUH_InTransfer(interrupt, data), 13, 0x20);
    check_data("interrupt IN in two parts, 8 + 3", XUH_InTransfer(interrupt, data), 11, 0x30);
    check_data("interrupt IN, late", XUH_InTransfer(interrupt, data), 4, 0x40);
    check_data("interrupt IN after a start-split that the hub did not see",
               XUH_InTransfer(interrupt, data), 6, 0x50);
    check_data("interrupt IN in two parts, 5 + 2", XUH_InTransfer(interrupt, data), 7, 0x80);
    check_data("interrupt IN in two parts, 5 + 6", XUH_InTransfer(interrupt, data), 11, 0x90);
    check_data("interrupt IN in two parts, 2 + 7", XUH_InTransfer(interrupt, data), 9, 0xa0);
    check_data("interrupt IN in two parts, 6 + 10", XUH_InTransfer(interrupt, data), 16, 0xb0);

    /* The slot gets no turn in the tick after its start-split. The hub has
     * the data only for the third complete-split, which must be in tick 4
     * after the start-split: so the first must be in tick 2. */
    queue(control_out, control_in, 0x58, 5);
    submit_and_starve(interrupt, 1);
    check_data("interrupt IN with no turn in tick 1", collect(interrupt), 5, 0x58);
    /* No turn in ticks 1 to 3: the one complete-split is in tick 4 */
    queue(control_out, control_in, 0x5c, 3);
    submit_and_starve(interrupt, 3);
    check_data("interrupt IN with no turn in ticks 1 to 3", collect(interrupt), 3, 0x5c);

    /* No data for some frames, with control transfers to the same device
     * meanwhile. Then the peer gets a packet. */
    expect("submit", XUH_SubmitIn(interrupt, data), 0);
    hwtimer_delay(delay_timer, 3 * MS);
    expect("no data yet", XUH_PollTransfer(interrupt), XUH_XFER_PENDING);
    queue(control_out, control_in, 0x60, 7);
    check_data("interrupt IN after frames with no data", collect(interrupt), 7, 0x60);

    /* Data with a bad CRC from the hub: a packet in one part, and the first
     * part of a packet in two parts. The hub does not keep the data of an
     * interrupt endpoint, so the packet is lost: an error, and no
     * complete-split after it. The device has its handshake, so the slot is
     * bound again, and the peer starts with DATA0 as after
     * ClearFeature(ENDPOINT_HALT). */
    for (unsigned parts = 1; parts <= 2; parts++)
    {
        queue(control_out, control_in, 0x20, parts == 1 ? 6 : 8); /* 5 + 3 bytes */
        expect(parts == 1 ? "interrupt IN with a bad CRC" : "interrupt IN with a bad CRC in its first part",
               XUH_InTransfer(interrupt, data), XUH_XFER_ERR_CRC);
        request(default_out, default_in, "start again for the peer", REQUEST_MODEL, MODEL_START_AGAIN);
        expect("bind after a bad CRC", XUH_BindSlot(interrupt, FULL_SPEED_DEVICE, 0x81), 0);
        expect("split after a bad CRC", XUH_ConfigureSplit(interrupt, HUB, HUB_PORT), 0);
        expect("interval after a bad CRC", XUH_ConfigureInterruptEndpoint(interrupt, 1), 0);
    }
    queue(control_out, control_in, 0x38, 5);
    check_data("interrupt IN after the bad CRCs", XUH_InTransfer(interrupt, data), 5, 0x38);

    /* No turn in ticks 1 to 4, which are all the ticks for the
     * complete-splits. The hub does not keep the result after them, so the
     * packet is lost: an error. The peer checks that there was no
     * complete-split. */
    queue(control_out, control_in, 0x68, 4);
    submit_and_starve(interrupt, 4);
    expect("interrupt IN with no turn in ticks 1 to 4", collect(interrupt), XUH_XFER_ERR_MISSED);

    /* An interval of 4 frames. The peer checks the frame of each start-split. */
    request(default_out, default_in, "interval of 4 for the peer", REQUEST_MODEL, MODEL_INTERVAL_4);
    expect("bind again", XUH_BindSlot(interrupt, FULL_SPEED_DEVICE, 0x81), 0);
    expect("split again", XUH_ConfigureSplit(interrupt, HUB, HUB_PORT), 0);
    expect("interval of 4 frames", XUH_ConfigureInterruptEndpoint(interrupt, 4), 0);
    expect("submit with an interval of 4", XUH_SubmitIn(interrupt, data), 0);
    hwtimer_delay(delay_timer, 10 * MS);
    expect("no data yet with an interval of 4", XUH_PollTransfer(interrupt), XUH_XFER_PENDING);
    queue(control_out, control_in, 0x70, 3);
    check_data("interrupt IN with an interval of 4", collect(interrupt), 3, 0x70);

    /* Cancel a transfer that has no data, in the middle of a frame */
    expect("submit to cancel", XUH_SubmitIn(interrupt, data), 0);
    hwtimer_delay(delay_timer, 5 * MS + 6000);
    unsigned start = get_reference_time();
    expect("cancel", XUH_CancelTransfer(interrupt), 0);
    expect("cancelled interrupt IN", collect(interrupt), XUH_XFER_ERR_CANCELLED);
    if (get_reference_time() - start > MS) expect("ticks to cancel", (int)(get_reference_time() - start), MS);
    queue(control_out, control_in, 0x78, 2);
    check_data("interrupt IN after a cancel", XUH_InTransfer(interrupt, data), 2, 0x78);

    request(default_out, default_in, "STALL for the peer", REQUEST_MODEL, MODEL_STALL);
    expect("interrupt IN with STALL", XUH_InTransfer(interrupt, data), XUH_XFER_ERR_STALL);

    request(default_out, default_in, "end of the test", REQUEST_DONE, 0);
    hwtimer_free(delay_timer);
    printstrln("PASS: interrupt split transactions");
    _Exit(0);
}
