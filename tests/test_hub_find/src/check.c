/* XUH_Host_WaitForClass() for a mass storage device. The device peer in
 * tests/test_hub_find.py has that device on the host port, behind a hub, or
 * not at all: the test checks what this application prints for each. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>

#include "xuh_host.h"
#include "xuh_msc.h"

/* Vendor requests of the peer: see tests/support/usb_bus.py */
#define VENDOR_IN 0xc0
#define VENDOR_OUT 0x40
#define REQUEST_PATTERN 1
#define REQUEST_DONE 0xff

static XUH_Host host, child;
static XUH_Device device;

static void expect(const char *what, int actual, int expected)
{
    if (actual == expected)
    {
        return;
    }
    printstr("FAIL: ");
    printstr(what);
    printstr(" returned ");
    printint(actual);
    printstr(", expected ");
    printintln(expected);
    _Exit(1);
}

void check_hub_find(chanend c_out[2], chanend c_in[2])
{
    XUH_Host *context = NULL;
    uint8_t data[8];
    unsigned received;

    XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], 1, &c_in[1], 1);
    XUH_Status status = XUH_Host_WaitForClass(&host, &child, &device, XUH_MSC_CLASS,
                                              XUH_MSC_SUBCLASS_SCSI, XUH_MSC_PROTOCOL_BULK_ONLY,
                                              &context);
    printstr("Status ");
    printint(status);
    printstr(", device ");
    printhex(device.vendorId);
    printstr(" at address ");
    printint(device.address);
    printstrln(status != XUH_OK ? ", not usable" : context == &host ? ", on the host port" : ", behind the hub");

    if (status == XUH_OK)
    {
        /* The context is that of the device */
        XUH_Ep ep;
        expect("control IN", XUH_Host_ControlIn(context, VENDOR_IN, REQUEST_PATTERN, 0x20, 0, data, 8,
                                                &received), XUH_OK);
        expect("control IN length", (int)received, 8);
        expect("control IN data", data[7], 0x27);
        expect("claim", XUH_Host_ClaimEndpoint(context, 0x02, &ep), XUH_OK);
    }
    expect("end of the test", XUH_Host_ControlNoData(&host, VENDOR_OUT, REQUEST_DONE, 0, 0), XUH_OK);
    printstrln("PASS: device search complete");
    _Exit(0);
}
