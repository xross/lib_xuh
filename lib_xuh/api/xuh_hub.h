/* USB hub class driver: port power, port reset and the enumeration of the
 * devices behind a hub.
 *
 * C API, with the same threading rules as xuh_host.h.
 *
 *     XUH_Hub hub;
 *     XUH_Host child[XUH_HUB_MAX_PORTS];
 *     XUH_Device device;
 *     if (XUH_Hub_Open(&hub, &host, &hub_device) == XUH_OK) {
 *         for (unsigned port = 1; port <= hub.portCount; port++) {
 *             if (XUH_Hub_EnumeratePort(&hub, port, &child[port - 1], &device) == XUH_OK) {
 *                 // Offer `device` to a class driver, with child[port - 1]
 *             }
 *         }
 *     }
 *
 * A full-speed device behind a high-speed hub is reached with split
 * transactions (see XUH_Host_EnumerateSplitChild()): its control, bulk and
 * interrupt IN endpoints can be used. A low-speed
 * device and a hub behind a hub are not supported. The removal of a
 * device is reported by XUH_Hub_WaitForChange(), but the host context and
 * the channel slots of the device are not released.
 */
#ifndef XUH_HUB_H_
#define XUH_HUB_H_

#include <stdint.h>
#include "xuh_host.h"

#define XUH_HUB_CLASS 0x09

/* wPortStatus bits, as XUH_Hub_GetPortStatus() returns them in `*status` */
#define XUH_HUB_PORT_CONNECTION   0x0001 /* A device is on the port */
#define XUH_HUB_PORT_ENABLE       0x0002 /* The port passes packets: it was reset */
#define XUH_HUB_PORT_OVER_CURRENT 0x0008
#define XUH_HUB_PORT_RESET        0x0010 /* Reset in progress */
#define XUH_HUB_PORT_POWER        0x0100
#define XUH_HUB_PORT_LOW_SPEED    0x0200
#define XUH_HUB_PORT_HIGH_SPEED   0x0400 /* Neither speed bit: full speed */

/* wPortChange bits, in `*change` */
#define XUH_HUB_CHANGE_CONNECTION   0x0001
#define XUH_HUB_CHANGE_ENABLE       0x0002
#define XUH_HUB_CHANGE_OVER_CURRENT 0x0008
#define XUH_HUB_CHANGE_RESET        0x0010

#ifndef __XC__

/* An open hub. Treat all but portCount, busCurrent and characteristics as
 * private. */
typedef struct {
    XUH_Host *host;
    uint8_t portCount;        /* Downstream ports, numbered from 1 */
    uint8_t busCurrent;       /* bHubContrCurrent: mA that the hub itself draws */
    uint16_t characteristics; /* wHubCharacteristics */
    uint8_t speed;            /* Of the hub: XUH_SPEED_HIGH or XUH_SPEED_FULL */
    uint8_t address;          /* Of the hub */
    uint8_t statusAddress;    /* Status change endpoint */
    uint8_t statusInterval;
    uint8_t statusActive;     /* A transfer is started on statusIn */
    uint8_t enabledPort;      /* A port that must be disabled before a port is reset, or 0 */
    XUH_Ep statusIn;          /* 0 until XUH_Hub_WaitForChange() claims a slot */
    uint32_t statusData[4];   /* The packet of that transfer */
} XUH_Hub;

/* Wait for a device with an interface of a class, with or without a hub: for
 * an application that uses one device. A negative subclass or protocol
 * matches any.
 *
 * Waits for the device on the host port and enumerates it, as
 * XUH_Host_WaitForDevice() does. If that device has such an interface, it is
 * the result, and `*context` is `host`. If it is a hub, the devices behind
 * it are enumerated, port by port, until one has such an interface: that
 * device is the result, and `*context` is `child`. Use `*context` and
 * `device` with the class driver, as after XUH_Host_WaitForDevice().
 *
 * The devices on the ports before the result are enumerated and not used.
 * The ports after it are not reset. The hub structure is not kept, so
 * XUH_Hub_WaitForChange() cannot be used: an application that needs more
 * than one device behind the hub uses XUH_Hub_Open() itself.
 * Returns XUH_ERR_UNSUPPORTED if no device has such an interface. If the
 * enumeration of a device behind the hub failed, and no other device has such
 * an interface, the result is the status of the first such failure: that
 * device can be the wanted one. In both cases `device` describes the last
 * device that was enumerated with success, which is the hub if there was no
 * other. The function has an XUH_Device on its stack. */
XUH_Status XUH_Hub_WaitForDevice(XUH_Host *host, XUH_Host *child, XUH_Device *device,
                                 int classCode, int subClass, int protocol, XUH_Host **context);

/* Open the hub class interface of an enumerated device: read the hub
 * descriptor, give power to every port, wait until the power is good and
 * the devices have had time to connect (XUH_HUB_CONNECT_TICKS), clear the
 * change bits of the ports, and wait that time again. A connection that the
 * hub reports after the clear is thus a new device, or one whose connection
 * was not stable, and a connection with no report has been stable for that
 * time.
 * Returns XUH_ERR_UNSUPPORTED, without using the bus, if the device is not a
 * hub, and XUH_ERR_NO_RESOURCE if it has more than XUH_HUB_MAX_PORTS ports.
 * Uses no channel slot. */
XUH_Status XUH_Hub_Open(XUH_Hub *hub, XUH_Host *host, const XUH_Device *device);

/* Read the status and the change bits of `port` (1 to hub->portCount). */
XUH_Status XUH_Hub_GetPortStatus(XUH_Hub *hub, unsigned port, unsigned *status, unsigned *change);

/* Reset `port`, wait for the device to recover and enumerate it, as
 * XUH_Host_EnumerateChild() does: `child` becomes the host context of the
 * device, which `device` describes. Only one device can have address 0, so
 * enumerate one port at a time. A device that connected after
 * XUH_Hub_Open() first gets XUH_HUB_CONNECT_TICKS to become stable. If the
 * device does not answer, the port is reset and the device is tried again,
 * XUH_HUB_ENUMERATE_ATTEMPTS times in all.
 * Returns XUH_ERR_DISCONNECTED if no device is on the port, or if its
 * connection is not yet stable (the hub then reports the port again),
 * XUH_ERR_UNSUPPORTED if the device is low speed, and
 * XUH_ERR_TIMEOUT if the reset does not complete. The port is disabled again
 * if the device cannot be enumerated. If that request fails, the next call
 * makes it again, and returns its error if it fails again. If a request
 * fails during the port reset, the hub can enable the port later: the next
 * call, for each port, first waits for the end of that reset and disables
 * the port, and returns the error if that fails.
 *
 * The call clears the connection report of the port only before it waits
 * for a stable connection, and it reads the port status again after that.
 * If the connection changes during a port reset, or between two tries, the
 * call returns XUH_ERR_DISCONNECTED and leaves the report: the hub then
 * reports the port again (XUH_Hub_WaitForChange()), also when the device
 * left and did not come back. */
XUH_Status XUH_Hub_EnumeratePort(XUH_Hub *hub, unsigned port, XUH_Host *child, XUH_Device *device);

/* Wait up to `ticks` reference clock ticks (any 32-bit value) for the hub to
 * report a change on its status change endpoint. Returns XUH_OK with a bit
 * for each port that has a change in `*ports` (bit 1 for port 1; bit 0 is
 * the hub itself), or XUH_ERR_TIMEOUT if there is none. Read the change with
 * XUH_Hub_GetPortStatus(). A change bit stays set, and is reported again,
 * until it is cleared: XUH_Hub_EnumeratePort() clears the bits of its port,
 * and XUH_Hub_ClearPortChanges() clears them without a reset. The hub gives
 * its reports at the interval of its endpoint, so a report can be older than
 * a call that has cleared the change since: the port status is what counts.
 * Returns XUH_ERR_PROTOCOL for a report that is too short to have a bit for
 * each port.
 * The first call claims one IN channel slot and keeps it, with a transfer
 * active between calls. It needs one free hardware timer on the tile during
 * the wait. Returns XUH_ERR_UNSUPPORTED if the hub has no status change
 * endpoint that the driver can use: one with packets of 12 bytes at most. */
XUH_Status XUH_Hub_WaitForChange(XUH_Hub *hub, unsigned ticks, unsigned *ports);

/* Clear the change bits in `change` (as from XUH_Hub_GetPortStatus()) of
 * `port`. */
XUH_Status XUH_Hub_ClearPortChanges(XUH_Hub *hub, unsigned port, unsigned change);

#endif /* __XC__ */
#endif
