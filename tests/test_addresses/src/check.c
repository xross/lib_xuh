/* Slots bound to different device addresses on one bus. The transfers are in
 * the order of the script of the device peer in tests/test_addresses.py. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>
#include <xcore/hwtimer.h>

#include "xuh.h"

#define DEVICE_A 5 /* The default device, once it has its address */
#define DEVICE_B 9

static uint8_t buffer[68] __attribute__((aligned(4)));
static uint8_t held[68] __attribute__((aligned(4)));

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

/* An 8-byte packet that matches pattern() in test_addresses.py */
static void out(XUH_Ep ep, const char *what, unsigned seed)
{
    for (unsigned i = 0; i < 8; i++) buffer[i] = (uint8_t)(seed + i);
    expect(what, XUH_OutTransfer(ep, buffer, 8), 0);
}

static void check(const uint8_t *data, const char *what, unsigned length, unsigned seed)
{
    for (unsigned i = 0; i < length; i++)
        if (data[i] != (uint8_t)(seed + i)) expect(what, data[i], (uint8_t)(seed + i));
}

static void in(XUH_Ep ep, const char *what, unsigned length, unsigned seed)
{
    expect(what, XUH_InTransfer(ep, buffer), (int)length);
    check(buffer, what, length, seed);
}

static void setup(XUH_Ep ep, const char *what, unsigned seed)
{
    for (unsigned i = 0; i < 8; i++) buffer[i] = (uint8_t)(seed + i);
    expect(what, XUH_SetupTransfer(ep, buffer), 0);
}

void check_addresses(chanend c_out[4], chanend c_in[4])
{
    /* Initialise every peer in the order the manager publishes its handles. */
    XUH_Ep control_out = XUH_InitEp(c_out[0]);
    XUH_Ep a_out = XUH_InitEp(c_out[1]);
    XUH_Ep b_out = XUH_InitEp(c_out[2]);
    XUH_Ep new_control_out = XUH_InitEp(c_out[3]);
    XUH_Ep control_in = XUH_InitEp(c_in[0]);
    XUH_Ep a_in = XUH_InitEp(c_in[1]);
    XUH_Ep b_in = XUH_InitEp(c_in[2]);
    XUH_Ep new_control_in = XUH_InitEp(c_in[3]);
    hwtimer_t timer = hwtimer_alloc();

    expect("device address 128", XUH_BindSlot(a_out, 128, 0x02), -1);
    expect("IN address on an OUT slot", XUH_BindSlot(a_out, DEVICE_B, 0x82), -1);
    expect("reserved address bits", XUH_BindSlot(a_out, DEVICE_B, 0x12), -1);
    expect("endpoint 0 of the default device", XUH_SetEndpointAddress(a_out, 0x00), -1);

    /* The default device has address 0 until it is given another. */
    setup(control_out, "SETUP to address 0", 0x10);
    in(control_in, "status from address 0", 0, 0);
    XUH_SetDeviceAddress(DEVICE_A);

    /* The same endpoint numbers on two devices, each slot with its own data
     * toggle. Device A's slots follow the default address. */
    expect("bind A OUT", XUH_SetEndpointAddress(a_out, 0x02), 0);
    expect("bind A IN", XUH_SetEndpointAddress(a_in, 0x82), 0);
    expect("bind B OUT", XUH_BindSlot(b_out, DEVICE_B, 0x02), 0);
    expect("bind B IN", XUH_BindSlot(b_in, DEVICE_B, 0x82), 0);
    expect("SETUP on a bulk slot", XUH_SubmitSetup(b_out, buffer), XUH_XFER_ERR_INVALID);
    out(a_out, "A OUT 0", 0x20);
    out(b_out, "B OUT 0", 0x30);
    out(a_out, "A OUT 1", 0x28);
    in(b_in, "B IN 0", 8, 0x40);
    in(a_in, "A IN 0", 8, 0x50);
    out(b_out, "B OUT 1", 0x38);
    in(a_in, "A IN 1", 5, 0x58);
    in(b_in, "B IN 1", 3, 0x48);

    /* A third device at address 0 is enumerated on its own control slots
     * while a transfer to device A waits: the peer answers that one with NAK
     * until its turn in the script. */
    expect("hold A IN", XUH_SubmitIn(a_in, held), 0);
    expect("bind a busy slot", XUH_BindSlot(a_in, DEVICE_B, 0x82), -1);
    hwtimer_delay(timer, 30000); /* 300 us: at least two microframes of NAKs */
    expect("bind control OUT", XUH_BindSlot(new_control_out, 0, 0x00), 0);
    expect("bind control IN", XUH_BindSlot(new_control_in, 0, 0x80), 0);
    setup(new_control_out, "second SETUP to address 0", 0x60);
    in(new_control_in, "data from address 0", 8, 0x68);
    expect("status to address 0", XUH_OutTransfer(new_control_out, buffer, 0), 0);

    /* The same slots follow that device to its new address. The data toggle
     * is not checked on a control IN slot. */
    expect("rebind control OUT", XUH_BindSlot(new_control_out, DEVICE_B, 0x00), 0);
    expect("rebind control IN", XUH_BindSlot(new_control_in, DEVICE_B, 0x80), 0);
    setup(new_control_out, "SETUP to B", 0x70);
    in(new_control_in, "control IN from B with DATA1", 8, 0x78);
    in(new_control_in, "control IN from B with DATA1 again", 3, 0x80);
    expect("status to B", XUH_OutTransfer(new_control_out, buffer, 0), 0);

    /* The default control slots were not changed. */
    setup(control_out, "SETUP to A", 0x88);
    in(control_in, "status from A", 0, 0);

    int result;
    do {
        result = XUH_PollTransfer(a_in);
    } while (result == XUH_XFER_PENDING);
    expect("held A IN", result, 6);
    check(held, "held A IN data", 6, 0x90);

    /* A slot bound again with XUH_SetEndpointAddress() goes back to the
     * default device, with DATA0. */
    expect("rebind B OUT to A", XUH_SetEndpointAddress(b_out, 0x03), 0);
    out(b_out, "A OUT on endpoint 3", 0x98);

    hwtimer_free(timer);
    printstrln("PASS: each slot uses its own device address");
    _Exit(0);
}
