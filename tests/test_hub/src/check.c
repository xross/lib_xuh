/* The hub driver against the hub of the device peer in tests/test_hub.py:
 * high-speed devices on ports 1 and 4, no device on port 2, a full-speed
 * device on port 3, a device on port 5 that leaves during its reset and a
 * device on port 6 that gives no answer and a low-speed device on port 7.
 * The devices on ports 3 and 4 give no answer after their first reset. */
#include <stdint.h>
#include <stdlib.h>
#include <print.h>
#include <xccompat.h>

#include "xuh_hub.h"

/* Vendor requests of the peer: see tests/support/usb_bus.py */
#define VENDOR_IN 0xc0
#define VENDOR_OUT 0x40
#define REQUEST_PATTERN 1
#define REQUEST_UNPLUG 3
#define REQUEST_PLUG 5
#define REQUEST_DONE 0xff

#define MS 100000u /* Reference clock ticks */

static XUH_Host host, child[4], extra;
static XUH_Device hub_device, device[4], none;
static XUH_Hub hub, not_a_hub;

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

/* A request for `length` bytes that count up from `seed` */
static void pattern_in(XUH_Host *context, const char *what, unsigned seed, unsigned length)
{
    uint8_t data[32];
    unsigned received = 99;
    expect(what, XUH_Host_ControlIn(context, VENDOR_IN, REQUEST_PATTERN, seed, 0, data, length,
                                    &received), XUH_OK);
    expect(what, (int)received, (int)length);
    for (unsigned i = 0; i < length; i++)
        if (data[i] != (uint8_t)(seed + i)) expect(what, data[i], (uint8_t)(seed + i));
}

static void port_status(const char *what, unsigned port, unsigned status, unsigned change)
{
    unsigned actual, actualChange;
    expect(what, XUH_Hub_GetPortStatus(&hub, port, &actual, &actualChange), XUH_OK);
    expect(what, (int)actual, (int)status);
    expect(what, (int)actualChange, (int)change);
}

void check_hub(chanend c_out[2], chanend c_in[3])
{
    unsigned ports = 99, status, change;
    XUH_Ep full_out, full_in;
    static uint8_t packet[72] __attribute__((aligned(4)));

    XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], 1, &c_in[1], 2);
    expect("hub", XUH_Host_WaitForDevice(&host, &hub_device), XUH_OK);
    expect("open the hub", XUH_Hub_Open(&hub, &host, &hub_device), XUH_OK);
    expect("ports", hub.portCount, 7);
    expect("current of the hub", hub.busCurrent, 100);

    /* Every port has power, and each device has connected. The driver has
     * cleared the reports of these connections. */
    port_status("port 1 with power", 1, XUH_HUB_PORT_POWER | XUH_HUB_PORT_CONNECTION, 0);
    port_status("port 2 with power", 2, XUH_HUB_PORT_POWER, 0);
    expect("status of port 0", XUH_Hub_GetPortStatus(&hub, 0, &status, &change), XUH_ERR_PROTOCOL);
    expect("status of port 8", XUH_Hub_GetPortStatus(&hub, 8, &status, &change), XUH_ERR_PROTOCOL);

    /* The device on port 1 connected only a moment before the driver cleared
     * the connection reports. The peer fails the test if the port is reset
     * before the connection has been stable for XUH_HUB_CONNECT_TICKS, so
     * this is the first call after the open. */
    expect("port 1", XUH_Hub_EnumeratePort(&hub, 1, &child[0], &device[0]), XUH_OK);
    expect("no change after the open", XUH_Hub_WaitForChange(&hub, 2 * MS, &ports), XUH_ERR_TIMEOUT);
    expect("address of the device on port 1", device[0].address, XUH_DEVICE_ADDRESS + 1);
    expect("device on port 1", device[0].vendorId, 0x2222);
    port_status("port 1 with its device", 1,
                XUH_HUB_PORT_POWER | XUH_HUB_PORT_CONNECTION | XUH_HUB_PORT_ENABLE |
                XUH_HUB_PORT_HIGH_SPEED, 0);
    expect("port 2, with no device", XUH_Hub_EnumeratePort(&hub, 2, &child[1], &device[1]),
           XUH_ERR_DISCONNECTED);
    /* A full-speed device: the hub makes its transactions. The device gives
     * no answer after the first reset of its port, so the hub has STALL as
     * the result, and the driver resets the port again. */
    expect("port 3, full speed", XUH_Hub_EnumeratePort(&hub, 3, &child[2], &device[2]), XUH_OK);
    expect("address of the device on port 3", device[2].address, XUH_DEVICE_ADDRESS + 2);
    expect("device on port 3", device[2].vendorId, 0x4444);
    expect("speed of the device on port 3", device[2].speed, XUH_SPEED_FULL);
    expect("control packet size of the device on port 3", device[2].maxPacketSize0, 8);
    port_status("port 3 with its device", 3,
                XUH_HUB_PORT_POWER | XUH_HUB_PORT_CONNECTION | XUH_HUB_PORT_ENABLE, 0);
    /* The device gives no answer after the first reset of its port: the
     * driver resets the port again. The address of the first try is not lost. */
    expect("port 4", XUH_Hub_EnumeratePort(&hub, 4, &child[3], &device[3]), XUH_OK);
    expect("address of the device on port 4", device[3].address, XUH_DEVICE_ADDRESS + 3);
    expect("speed of the device on port 4", device[3].speed, XUH_SPEED_HIGH);
    expect("device on port 4", device[3].vendorId, 0x3333);
    /* The device leaves during the reset: no wait for the end of a reset
     * that the hub does not report */
    expect("port 5, device leaves", XUH_Hub_EnumeratePort(&hub, 5, &extra, &none),
           XUH_ERR_DISCONNECTED);
    /* The driver leaves the connection report, so that the hub reports the
     * port: the next call clears it, and finds that no device came back */
    port_status("port 5 after its device left", 5, XUH_HUB_PORT_POWER, XUH_HUB_CHANGE_CONNECTION);
    expect("port 5, with no device", XUH_Hub_EnumeratePort(&hub, 5, &extra, &none),
           XUH_ERR_DISCONNECTED);
    port_status("port 5 after the second call", 5, XUH_HUB_PORT_POWER, 0);
    /* The device gives no answer, and the connection of the port changes
     * during that try: the driver does not reset the port again, and leaves
     * the report */
    expect("port 6, connection not stable", XUH_Hub_EnumeratePort(&hub, 6, &extra, &none),
           XUH_ERR_DISCONNECTED);
    port_status("port 6 after the change", 6,
                XUH_HUB_PORT_POWER | XUH_HUB_PORT_CONNECTION | XUH_HUB_PORT_HIGH_SPEED,
                XUH_HUB_CHANGE_CONNECTION);
    /* No answer at each try: the driver gives up and disables the port */
    expect("port 6, no answer", XUH_Hub_EnumeratePort(&hub, 6, &extra, &none), XUH_ERR_TIMEOUT);
    port_status("port 6 after the tries", 6,
                XUH_HUB_PORT_POWER | XUH_HUB_PORT_CONNECTION | XUH_HUB_PORT_HIGH_SPEED, 0);
    /* A low-speed device: the port is disabled again */
    expect("port 7, low speed", XUH_Hub_EnumeratePort(&hub, 7, &extra, &none), XUH_ERR_UNSUPPORTED);
    port_status("port 7 after the reset", 7,
                XUH_HUB_PORT_POWER | XUH_HUB_PORT_CONNECTION | XUH_HUB_PORT_LOW_SPEED, 0);
    expect("port 8", XUH_Hub_EnumeratePort(&hub, 8, &extra, &none), XUH_ERR_PROTOCOL);
    expect("open a device that is not a hub", XUH_Hub_Open(&not_a_hub, &child[0], &device[0]),
           XUH_ERR_UNSUPPORTED);

    /* The enumeration cleared the change bits: the hub has nothing to
     * report. But its status change endpoint can have given a report while
     * port 5 or port 6 had its connection report: such a report is older
     * than the calls that cleared those. */
    {
        XUH_Status report = XUH_Hub_WaitForChange(&hub, 2 * MS, &ports);
        if (report == XUH_OK)
        {
            expect("ports of the old report", (int)(ports & ~0x60u), 0);
            port_status("port 5 after the old report", 5, XUH_HUB_PORT_POWER, 0);
            report = XUH_Hub_WaitForChange(&hub, 2 * MS, &ports);
        }
        expect("no change", report, XUH_ERR_TIMEOUT);
    }
    pattern_in(&child[0], "control IN from port 1", 0x20, 20);
    pattern_in(&child[3], "control IN from port 4", 0x30, 20);
    pattern_in(&host, "control IN from the hub", 0x10, 20);

    /* Split transactions to the full-speed device: a control transfer in
     * packets of 8 bytes, and its bulk endpoints */
    pattern_in(&child[2], "control IN from port 3", 0x40, 20);
    expect("claim OUT of the full-speed device", XUH_Host_ClaimEndpoint(&child[2], 0x02, &full_out),
           XUH_OK);
    expect("claim IN of the full-speed device", XUH_Host_ClaimEndpoint(&child[2], 0x82, &full_in),
           XUH_OK);
    for (unsigned i = 0; i < 8; i++) packet[i] = (uint8_t)(0x60 + i);
    expect("OUT to the full-speed device", XUH_OutTransfer(full_out, packet, 8), 0);
    expect("IN from the full-speed device", XUH_InTransfer(full_in, packet), 8);
    for (unsigned i = 0; i < 8; i++)
        if (packet[i] != (uint8_t)(0x70 + i)) expect("IN data of the full-speed device", packet[i], 0x70 + i);
    pattern_in(&child[3], "control IN from port 4 after split transactions", 0x38, 8);

    /* The peer takes the device off port 4. The hub reports the port until
     * the change is cleared. */
    expect("unplug", XUH_Host_ControlNoData(&host, VENDOR_OUT, REQUEST_UNPLUG, 4, 0), XUH_OK);
    /* The first report of the peer has no data: not a report of no change */
    expect("report with no data", XUH_Hub_WaitForChange(&hub, 20 * MS, &ports), XUH_ERR_PROTOCOL);
    expect("change after the removal", XUH_Hub_WaitForChange(&hub, 20 * MS, &ports), XUH_OK);
    expect("port with the removal", (int)ports, 0x10);
    port_status("port 4 with no device", 4, XUH_HUB_PORT_POWER, XUH_HUB_CHANGE_CONNECTION);
    /* The device comes back just before the driver clears that report, so
     * the hub has no report of the new connection. The driver reads the
     * status again after the clear, finds the device, and gives it the time
     * of a new connection. */
    expect("port 4, device back", XUH_Hub_EnumeratePort(&hub, 4, &child[3], &device[3]), XUH_OK);
    expect("new address of the device on port 4", device[3].address, XUH_DEVICE_ADDRESS + 4);
    expect("device back on port 4", device[3].vendorId, 0x3333);
    expect("no change after the clear", XUH_Hub_WaitForChange(&hub, 2 * MS, &ports), XUH_ERR_TIMEOUT);
    pattern_in(&child[3], "control IN from port 4 after it came back", 0x38, 8);
    pattern_in(&child[0], "control IN from port 1 after the removal", 0x28, 8);

    /* The peer puts a device on port 2. Its connection changes again at
     * first: the driver does not reset the port then, and the hub reports
     * the port again. */
    expect("plug", XUH_Host_ControlNoData(&host, VENDOR_OUT, REQUEST_PLUG, 2, 0), XUH_OK);
    expect("change after the connection", XUH_Hub_WaitForChange(&hub, 20 * MS, &ports), XUH_OK);
    expect("port with the connection", (int)ports, 0x04);
    expect("port 2, not stable", XUH_Hub_EnumeratePort(&hub, 2, &extra, &none), XUH_ERR_DISCONNECTED);
    expect("change reported again", XUH_Hub_WaitForChange(&hub, 20 * MS, &ports), XUH_OK);
    expect("port reported again", (int)ports, 0x04);
    /* The peer fails the first status read in the reset of port 2. The hub
     * goes on with the reset, and enables the port at its end, with a
     * device that answers at address 0. So the next call, for each port,
     * first waits for that end and disables port 2. The peer fails the test
     * for a port reset during the reset of a port. */
    expect("port 2, status read fails in its reset", XUH_Hub_EnumeratePort(&hub, 2, &extra, &none),
           XUH_ERR_STALL);
    expect("port 5 after a reset with no known end", XUH_Hub_EnumeratePort(&hub, 5, &extra, &none),
           XUH_ERR_DISCONNECTED);
    port_status("port 2, disabled after its reset", 2,
                XUH_HUB_PORT_POWER | XUH_HUB_PORT_CONNECTION | XUH_HUB_PORT_HIGH_SPEED, 0);
    expect("port 2, stable", XUH_Hub_EnumeratePort(&hub, 2, &extra, &none), XUH_OK);
    expect("device on port 2", none.vendorId, 0x7777);
    pattern_in(&extra, "control IN from port 2", 0x48, 8);

    expect("end of the test", XUH_Host_ControlNoData(&host, VENDOR_OUT, REQUEST_DONE, 0, 0), XUH_OK);
    printstrln("PASS: devices behind the hub enumerated");
    _Exit(0);
}
