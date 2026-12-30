/* Split transactions to a full-speed device behind a high-speed hub. The
 * device peer in tests/test_split.py has the hub at address 3, the
 * full-speed device at address 9 on port 2 of the hub, and a high-speed
 * device at address 5. They have their addresses from the start. */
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
#define REQUEST_STORE 2
#define REQUEST_QUEUE 4
#define REQUEST_MODEL 6
#define REQUEST_DONE 0xff

#define MS 100000u /* Reference clock ticks */

static uint8_t buffer[72] __attribute__((aligned(4)));
static uint8_t held[72] __attribute__((aligned(4)));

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

static void check_pattern(const char *what, unsigned length, unsigned seed)
{
    for (unsigned i = 0; i < length; i++)
        if (buffer[i] != (uint8_t)(seed + i)) expect(what, buffer[i], (uint8_t)(seed + i));
}

/* A control transfer that returns `length` bytes that count up from `seed`,
 * in packets of `packet` bytes */
static void control_in(XUH_Ep out, XUH_Ep in, const char *what, unsigned seed, unsigned length,
                       unsigned packet)
{
    setup(out, what, VENDOR_IN, REQUEST_PATTERN, seed, length);
    for (unsigned received = 0; received < length; received += packet) {
        unsigned expected = length - received < packet ? length - received : packet;
        expect(what, XUH_InTransfer(in, buffer), (int)expected);
        check_pattern(what, expected, seed + received);
    }
    expect(what, XUH_OutTransfer(out, buffer, 0), 0);
}

/* A control transfer with `length` bytes of data that count up from `seed` */
static void control_out(XUH_Ep out, XUH_Ep in, const char *what, unsigned request, unsigned value,
                        unsigned seed, unsigned length, unsigned packet)
{
    setup(out, what, VENDOR_OUT, request, value, length);
    for (unsigned sent = 0; sent < length; sent += packet) {
        unsigned count = length - sent < packet ? length - sent : packet;
        for (unsigned i = 0; i < count; i++) buffer[i] = (uint8_t)(seed + sent + i);
        expect(what, XUH_OutTransfer(out, buffer, count), 0);
    }
    expect(what, XUH_InTransfer(in, buffer), 0);
}

static void bulk_out(XUH_Ep ep, const char *what, unsigned seed)
{
    for (unsigned i = 0; i < 8; i++) buffer[i] = (uint8_t)(seed + i);
    expect(what, XUH_OutTransfer(ep, buffer, 8), 0);
}

static void bulk_in(XUH_Ep ep, const char *what, unsigned length, unsigned seed)
{
    expect(what, XUH_InTransfer(ep, buffer), (int)length);
    check_pattern(what, length, seed);
}

/* Tell the peer that the hub must not answer the next start-split (1) or
 * complete-split (2), or that the device must send its bulk IN packet of
 * before one more time (3) */
static void silence(XUH_Ep out, XUH_Ep in, unsigned phase)
{
    setup(out, "request to the peer", VENDOR_OUT, REQUEST_MODEL, phase, 0);
    expect("request to the peer", XUH_InTransfer(in, buffer), 0);
}

void check_split(chanend c_out[4], chanend c_in[4])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_Ep default_out = XUH_InitEp(c_out[0]);
    XUH_Ep split_control_out = XUH_InitEp(c_out[1]);
    XUH_Ep split_out = XUH_InitEp(c_out[2]);
    XUH_Ep direct_out = XUH_InitEp(c_out[3]);
    XUH_Ep default_in = XUH_InitEp(c_in[0]);
    XUH_Ep split_control_in = XUH_InitEp(c_in[1]);
    XUH_Ep split_in = XUH_InitEp(c_in[2]);
    XUH_Ep refused_in = XUH_InitEp(c_in[3]);
    hwtimer_t timer = hwtimer_alloc();
    int result;

    /* The bus speed is known when a transfer has completed */
    XUH_SetDeviceAddress(HIGH_SPEED_DEVICE);
    expect("bind before the bus speed is known", XUH_BindSlot(split_out, FULL_SPEED_DEVICE, 0x02), 0);
    expect("split before the bus speed is known", XUH_ConfigureSplit(split_out, HUB, HUB_PORT), -1);
    control_in(default_out, default_in, "control IN from the high-speed device", 0x10, 20, 64);

    expect("bind", XUH_BindSlot(split_control_out, FULL_SPEED_DEVICE, 0x00) |
           XUH_BindSlot(split_control_in, FULL_SPEED_DEVICE, 0x80) |
           XUH_BindSlot(split_out, FULL_SPEED_DEVICE, 0x02) |
           XUH_BindSlot(split_in, FULL_SPEED_DEVICE, 0x82) |
           XUH_BindSlot(refused_in, FULL_SPEED_DEVICE, 0x83) |
           XUH_BindSlot(direct_out, HIGH_SPEED_DEVICE, 0x02), 0);
    expect("hub address 128", XUH_ConfigureSplit(split_out, 128, HUB_PORT), -1);
    expect("hub port 0", XUH_ConfigureSplit(split_out, HUB, 0), -1);
    expect("hub port 128", XUH_ConfigureSplit(split_out, HUB, 128), -1);
    expect("ISO slot", XUH_ConfigureIsoEndpoint(refused_in, 64, 1), 0);
    expect("split of an ISO slot", XUH_ConfigureSplit(refused_in, HUB, HUB_PORT), -1);
    expect("bind again", XUH_BindSlot(refused_in, FULL_SPEED_DEVICE, 0x83), 0);
    expect("interrupt slot", XUH_ConfigureInterruptEndpoint(refused_in, 4), 0);
    expect("split of an interrupt slot", XUH_ConfigureSplit(refused_in, HUB, HUB_PORT), -1);
    expect("bind again", XUH_BindSlot(refused_in, FULL_SPEED_DEVICE, 0x83), 0);
    expect("split", XUH_ConfigureSplit(split_control_out, HUB, HUB_PORT) |
           XUH_ConfigureSplit(split_control_in, HUB, HUB_PORT) |
           XUH_ConfigureSplit(split_out, HUB, HUB_PORT) | XUH_ConfigureSplit(split_in, HUB, HUB_PORT) |
           XUH_ConfigureSplit(refused_in, HUB, HUB_PORT), 0);
    expect("interval of a split OUT slot", XUH_ConfigureInterruptEndpoint(split_out, 4), -1);
    expect("ISO on a split slot", XUH_ConfigureIsoEndpoint(split_in, 64, 1), -1);

    /* Control transfers, with control packets of 8 bytes. The hub refuses
     * the first two start-splits. */
    control_in(split_control_out, split_control_in, "split control IN", 0x20, 20, 8);
    control_out(split_control_out, split_control_in, "split control OUT", REQUEST_STORE, 0, 0x30, 10, 8);
    setup(split_control_out, "split SETUP of a request that the device refuses", 0x80, 6, 3 << 8, 4);
    expect("split STALL", XUH_InTransfer(split_control_in, buffer), XUH_XFER_ERR_STALL);

    /* Bulk OUT: the device refuses the first packet two times */
    bulk_out(split_out, "split OUT 0", 0x40);
    bulk_out(split_out, "split OUT 1", 0x48);
    bulk_out(split_out, "split OUT 2", 0x50);

    /* Bulk IN: the device refuses the first packet one time, and the hub
     * sends its data with a bad CRC the first time */
    bulk_in(split_in, "split IN of a full packet", 64, 0x60);
    bulk_in(split_in, "split IN of a short packet", 5, 0xa0);
    bulk_in(split_in, "split IN of no data", 0, 0);

    /* An IN that the device refuses stays active while other transfers are
     * made, with and without split transactions */
    expect("submit a refused split IN", XUH_SubmitIn(refused_in, held), 0);
    for (unsigned n = 0; n < 3; n++) {
        bulk_out(direct_out, "OUT to the high-speed device", 0xb0 + 8 * n);
        bulk_out(split_out, "split OUT beside a refused IN", 0x58 + 8 * n);
    }
    control_in(split_control_out, split_control_in, "split control IN beside a refused IN", 0x28, 12, 8);
    expect("refused split IN", XUH_PollTransfer(refused_in), XUH_XFER_PENDING);

    /* Cancel it in the middle of a microframe, when the hub has accepted a
     * start-split: the host first gets the result of that. The transfers
     * before this complete at the start of a microframe. */
    hwtimer_delay(timer, MS + 6000);
    unsigned start = get_reference_time();
    expect("cancel", XUH_CancelTransfer(refused_in), 0);
    do {
        result = XUH_PollTransfer(refused_in);
    } while (result == XUH_XFER_PENDING);
    expect("cancelled split IN", result, XUH_XFER_ERR_CANCELLED);
    if (get_reference_time() - start > 5 * MS) expect("ticks to cancel", (int)(get_reference_time() - start), 5 * MS);

    /* The slot works afterwards: the peer gets a packet for that endpoint */
    control_out(split_control_out, split_control_in, "queue a packet", REQUEST_QUEUE, 3, 0xc0, 6, 8);
    expect("split IN after a cancel", XUH_InTransfer(refused_in, held), 6);
    for (unsigned i = 0; i < 6; i++)
        if (held[i] != (uint8_t)(0xc0 + i)) expect("split IN data after a cancel", held[i], 0xc0 + i);

    /* A hub that does not answer: the transfer ends with a timeout, and the
     * host makes no more split transactions for it. The peer fails the test
     * if a complete-split comes for a result that the hub does not have. */
    for (unsigned phase = 1; phase <= 2; phase++) {
        const char *what = phase == 1 ? "split with no answer to the start-split"
                                      : "split with no answer to the complete-split";
        silence(default_out, default_in, phase);
        for (unsigned i = 0; i < 8; i++) buffer[i] = (uint8_t)(0xd0 + i);
        expect(what, XUH_OutTransfer(split_out, buffer, 8), XUH_XFER_ERR_TIMEOUT);
        silence(default_out, default_in, phase);
        expect(what, XUH_InTransfer(split_in, buffer), XUH_XFER_ERR_TIMEOUT);
    }
    /* ERR is an answer for an interrupt endpoint only. On a bulk slot it
     * ends the transfer: with no service period, the slot would be tried
     * again with no end. */
    silence(default_out, default_in, 4);
    expect("split IN with ERR from the hub", XUH_InTransfer(split_in, buffer), XUH_XFER_ERR_PROTOCOL);
    /* The slots work afterwards, with the data toggles that they had */
    bulk_out(split_out, "split OUT after the timeouts", 0x70);
    control_out(split_control_out, split_control_in, "queue a packet after the timeouts", REQUEST_QUEUE,
                2, 0xe0, 7, 8);
    bulk_in(split_in, "split IN after the timeouts", 7, 0xe0);

    /* The device sends that packet one more time, as when it did not get
     * the handshake of the hub: the data PID is not the expected one. The
     * host drops the packet and sends no handshake, which the hub does not
     * expect. The transfer stays active: a new start-split gets the next
     * packet, with the data PID that the host expects. */
    silence(default_out, default_in, 3);
    control_out(split_control_out, split_control_in, "queue a packet after a repeated one", REQUEST_QUEUE,
                2, 0xe8, 5, 8);
    bulk_in(split_in, "split IN after a repeated packet", 5, 0xe8);
    control_out(split_control_out, split_control_in, "queue one more packet", REQUEST_QUEUE, 2, 0xf0, 3, 8);
    bulk_in(split_in, "split IN with the next data PID", 3, 0xf0);

    setup(default_out, "end of the test", VENDOR_OUT, REQUEST_DONE, 0, 0);
    expect("end of the test", XUH_InTransfer(default_in, buffer), 0);
    hwtimer_free(timer);
    printstrln("PASS: split transactions");
    _Exit(0);
}
