/* Three devices on one bus, as below a hub: the first device and two that
 * XUH_Host_EnumerateChild() adds. The device peer in tests/test_host_child.py
 * has the devices. It puts each child on the bus, at address 0, when the
 * device before it has its configuration. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>
#include <xcore/parallel.h>

#include "xuh_host.h"

/* Vendor requests of the peer: see tests/support/usb_bus.py */
#define VENDOR_IN 0xc0
#define VENDOR_OUT 0x40
#define REQUEST_PATTERN 1
#define REQUEST_STORE 2
#define REQUEST_DONE 0xff

static XUH_Host first, child_a, child_b;
static XUH_Device device;
static uint8_t buffer[68] __attribute__((aligned(4)));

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

static void check_device(const char *what, unsigned address, unsigned vendor,
                         unsigned maxPacketSize0, unsigned interfaceClass)
{
    expect(what, device.address, (int)address);
    expect(what, device.vendorId, (int)vendor);
    expect(what, device.maxPacketSize0, (int)maxPacketSize0);
    expect(what, device.speed, XUH_SPEED_HIGH);
    expect(what, device.interfaceCount, 1);
    expect(what, device.interfaces[0].classCode, (int)interfaceClass);
}

/* A request for `length` bytes that count up from `seed` */
static void pattern_in(XUH_Host *host, const char *what, unsigned seed, unsigned length)
{
    uint8_t data[32];
    unsigned received = 99;
    expect(what, XUH_Host_ControlIn(host, VENDOR_IN, REQUEST_PATTERN, seed, 0, data, length,
                                    &received), XUH_OK);
    expect(what, (int)received, (int)length);
    for (unsigned i = 0; i < length; i++)
        if (data[i] != (uint8_t)(seed + i)) expect(what, data[i], (uint8_t)(seed + i));
}

static void bulk_out(XUH_Ep ep, const char *what, unsigned seed)
{
    for (unsigned i = 0; i < 8; i++) buffer[i] = (uint8_t)(seed + i);
    expect(what, XUH_OutTransfer(ep, buffer, 8), 0);
}

static void bulk_in(XUH_Ep ep, const char *what, unsigned length, unsigned seed)
{
    expect(what, XUH_InTransfer(ep, buffer), (int)length);
    for (unsigned i = 0; i < length; i++)
        if (buffer[i] != (uint8_t)(seed + i)) expect(what, buffer[i], (uint8_t)(seed + i));
}

/* Control transfers to one device, while another task makes them to another */
DECLARE_JOB(repeat_pattern_in, (XUH_Host *, unsigned));

void repeat_pattern_in(XUH_Host *host, unsigned seed)
{
    for (unsigned n = 0; n < 6; n++)
        pattern_in(host, "control IN with two tasks", seed + n, 20);
}

void check_host_child(chanend c_out[3], chanend c_in[3])
{
    uint8_t data[10];
    XUH_Ep first_in, a_out, a_in, b_out, none;

    XUH_Host_Init(&first, c_out[0], c_in[0], &c_out[1], 2, &c_in[1], 2);
    expect("child before the first device", XUH_Host_EnumerateChild(&first, &child_a, &device),
           XUH_ERR_UNSUPPORTED);
    expect("first device", XUH_Host_WaitForDevice(&first, &device), XUH_OK);
    check_device("first device", XUH_DEVICE_ADDRESS, 0x1111, 64, 0x09);
    expect("child A", XUH_Host_EnumerateChild(&first, &child_a, &device), XUH_OK);
    check_device("child A", XUH_DEVICE_ADDRESS + 1, 0x2222, 64, 0x08);
    /* The parent can be a child: it is on the same bus */
    expect("child B", XUH_Host_EnumerateChild(&child_a, &child_b, &device), XUH_OK);
    check_device("child B", XUH_DEVICE_ADDRESS + 2, 0x3333, 8, 0xff);
    expect("wait for a device on a child", XUH_Host_WaitForDevice(&child_a, &device),
           XUH_ERR_UNSUPPORTED);

    /* A control transfer goes to the device of its context. Child B has
     * control packets of 8 bytes, so its data stages have three packets. */
    pattern_in(&first, "control IN from the first device", 0x10, 20);
    pattern_in(&child_b, "control IN from child B", 0x30, 20);
    pattern_in(&child_a, "control IN from child A", 0x20, 20);
    for (unsigned i = 0; i < 10; i++) data[i] = (uint8_t)(0x40 + i);
    expect("control OUT to child A",
           XUH_Host_ControlOut(&child_a, VENDOR_OUT, REQUEST_STORE, 0, 0, data, 10), XUH_OK);
    for (unsigned i = 0; i < 10; i++) data[i] = (uint8_t)(0x50 + i);
    expect("control OUT to child B",
           XUH_Host_ControlOut(&child_b, VENDOR_OUT, REQUEST_STORE, 0, 0, data, 10), XUH_OK);
    expect("STALL from child A",
           XUH_Host_ControlIn(&child_a, XUH_DIR_IN, 6, 3 << 8, 0, data, 4, NULL), XUH_ERR_STALL);
    pattern_in(&first, "control IN after a STALL", 0x18, 4);

    /* Data slots come from one pool. Each has the address of its device. */
    expect("claim IN of the first device", XUH_Host_ClaimEndpoint(&first, 0x81, &first_in), XUH_OK);
    expect("claim OUT of child A", XUH_Host_ClaimEndpoint(&child_a, 0x02, &a_out), XUH_OK);
    expect("claim IN of child A", XUH_Host_ClaimEndpoint(&child_a, 0x82, &a_in), XUH_OK);
    expect("claim endpoint 0", XUH_Host_ClaimEndpoint(&child_b, 0x00, &none), XUH_ERR_PROTOCOL);
    expect("claim OUT of child B", XUH_Host_ClaimEndpoint(&child_b, 0x02, &b_out), XUH_OK);
    expect("claim with no free slot", XUH_Host_ClaimEndpoint(&child_b, 0x81, &none),
           XUH_ERR_NO_RESOURCE);
    /* A slot that one device gives back can go to another */
    expect("release a slot that is not claimed", XUH_Host_ReleaseEndpoint(&child_b, 0), XUH_ERR_PROTOCOL);
    expect("release IN of child A", XUH_Host_ReleaseEndpoint(&child_a, a_in), XUH_OK);
    expect("release it again", XUH_Host_ReleaseEndpoint(&child_a, a_in), XUH_ERR_PROTOCOL);
    /* An endpoint that has a slot gets no second one, also when a slot is free */
    expect("claim IN of the first device a second time", XUH_Host_ClaimEndpoint(&first, 0x81, &none),
           XUH_ERR_PROTOCOL);
    expect("claim it for child B", XUH_Host_ClaimEndpoint(&child_b, 0x81, &none), XUH_OK);
    /* Child A kept its handle, which is now that of the slot of child B.
     * Child B still has the slot after this: it can give it back. */
    expect("release the slot of child B with the context of child A",
           XUH_Host_ReleaseEndpoint(&child_a, a_in), XUH_ERR_PROTOCOL);
    expect("give it back", XUH_Host_ReleaseEndpoint(&child_b, none), XUH_OK);
    expect("claim IN of child A again", XUH_Host_ClaimEndpoint(&child_a, 0x82, &a_in), XUH_OK);
    bulk_out(a_out, "OUT to child A", 0x60);
    bulk_out(b_out, "OUT to child B", 0x70);
    bulk_in(first_in, "IN from the first device", 1, 0x02);
    bulk_in(a_in, "IN from child A", 8, 0x80);
    bulk_out(a_out, "second OUT to child A", 0x68);

    /* A slot that is claimed again starts with DATA0. After three packets
     * the endpoint of the device expects DATA1: the claim makes the device
     * start with DATA0 too. The peer does not accept a wrong data PID. */
    bulk_out(a_out, "third OUT to child A", 0x58);
    expect("release OUT of child A", XUH_Host_ReleaseEndpoint(&child_a, a_out), XUH_OK);
    expect("claim OUT of child A again", XUH_Host_ClaimEndpoint(&child_a, 0x02, &a_out), XUH_OK);
    bulk_out(a_out, "OUT to child A on the new slot", 0x48);

    /* An endpoint that has a slot gets no second one, and no request goes
     * to the device: the slot in use keeps its data toggle. The same with no
     * free slot. */
    expect("claim OUT of child A a second time", XUH_Host_ClaimEndpoint(&child_a, 0x02, &none),
           XUH_ERR_PROTOCOL);
    expect("claim IN of child A a second time", XUH_Host_ClaimEndpoint(&child_a, 0x82, &none),
           XUH_ERR_PROTOCOL);
    bulk_out(a_out, "OUT to child A after the claims that failed", 0x40);

    /* A device can answer STALL to ClearFeature(ENDPOINT_HALT), as for an ISO
     * endpoint, which has no data toggle: the peer does that for this
     * endpoint of child B. The claim is good. After two packets the endpoint
     * expects DATA0, as the new slot sends. */
    bulk_out(b_out, "second OUT to child B", 0x78);
    expect("release OUT of child B", XUH_Host_ReleaseEndpoint(&child_b, b_out), XUH_OK);
    /* An address that is not an endpoint address, while an OUT slot is free
     * and endpoint 2 of child A had a slot: no request goes to the device */
    expect("claim an address with reserved bits", XUH_Host_ClaimEndpoint(&child_a, 0x12, &none),
           XUH_ERR_PROTOCOL);
    expect("claim OUT of child B again", XUH_Host_ClaimEndpoint(&child_b, 0x02, &b_out), XUH_OK);
    bulk_out(b_out, "OUT to child B on the new slot", 0x7c);
    pattern_in(&child_b, "control IN from child B after the STALL", 0x38, 8);

    /* Two tasks: the control transfers of two devices do not mix */
    PAR_JOBS(PJOB(repeat_pattern_in, (&first, 0x90)), PJOB(repeat_pattern_in, (&child_b, 0xa0)));

    expect("end of the test", XUH_Host_ControlNoData(&first, VENDOR_OUT, REQUEST_DONE, 0, 0), XUH_OK);
    printstrln("PASS: three devices share the control slots");
    _Exit(0);
}
