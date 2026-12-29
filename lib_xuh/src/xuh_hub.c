#include <string.h>
#include <xcore/hwtimer.h>

#include "xuh_hub.h"

/* XUH_Hub_WaitForChange() returns one bit for the hub and one for each port */
#if XUH_HUB_MAX_PORTS > 31
#error XUH_HUB_MAX_PORTS must not be more than 31
#endif

enum {
    /* bmRequestType */
    HUB_IN = 0xa0,
    PORT_IN = 0xa3,
    PORT_OUT = 0x23,

    REQ_GET_STATUS = 0,
    REQ_CLEAR_FEATURE = 1,
    REQ_SET_FEATURE = 3,
    REQ_GET_DESCRIPTOR = 6,

    DESC_HUB = 0x29,
    HUB_DESC_BYTES = 7,     /* Before the bitmaps of the ports */

    /* Port features */
    FEATURE_ENABLE = 1,
    FEATURE_RESET = 4,
    FEATURE_POWER = 8,
    FEATURE_C_CONNECTION = 16,
    FEATURE_C_ENABLE = 17,
    FEATURE_C_SUSPEND = 18,
    FEATURE_C_OVER_CURRENT = 19,
    FEATURE_C_RESET = 20,

    RESET_POLLS = 50
};

static void wait_ticks(unsigned ticks)
{
    hwtimer_t timer = hwtimer_alloc();
    hwtimer_delay(timer, ticks);
    hwtimer_free(timer);
}

static XUH_Status set_port_feature(XUH_Hub *hub, unsigned port, unsigned feature)
{
    return XUH_Host_ControlNoData(hub->host, PORT_OUT, REQ_SET_FEATURE, feature, port);
}

static XUH_Status clear_port_feature(XUH_Hub *hub, unsigned port, unsigned feature)
{
    return XUH_Host_ControlNoData(hub->host, PORT_OUT, REQ_CLEAR_FEATURE, feature, port);
}

XUH_Status XUH_Hub_Open(XUH_Hub *hub, XUH_Host *host, const XUH_Device *device)
{
    uint8_t desc[HUB_DESC_BYTES];
    unsigned received;
    XUH_Status status;

    memset(hub, 0, sizeof(*hub));
    int index = XUH_Device_FindInterface(device, XUH_HUB_CLASS, -1, -1);
    if (index < 0) return XUH_ERR_UNSUPPORTED;
    hub->host = host;
    hub->speed = device->speed;
    hub->address = device->address;
    const XUH_InterfaceInfo *interface = &device->interfaces[index];
    for (unsigned i = 0; i < interface->endpointCount; i++) {
        const XUH_EndpointInfo *endpoint = &interface->endpoints[i];
        if ((endpoint->address & XUH_DIR_IN) &&
            (endpoint->attributes & XUH_EP_TYPE_MASK) == XUH_EP_TYPE_INTERRUPT) {
            /* An endpoint whose packets do not fit the buffer in the hub
             * structure, or with an interval that the transport refuses, is
             * not used: XUH_Hub_WaitForChange() is then not supported. */
            unsigned longest = device->speed == XUH_SPEED_HIGH ? 16 : 255;
            if (endpoint->maxPacketSize + 4u <= sizeof(hub->statusData) &&
                endpoint->interval && endpoint->interval <= longest) {
                hub->statusAddress = endpoint->address;
                hub->statusInterval = endpoint->interval;
            }
            break;
        }
    }

    status = XUH_Host_ControlIn(host, HUB_IN, REQ_GET_DESCRIPTOR, DESC_HUB << 8, 0,
                                desc, sizeof(desc), &received);
    if (status != XUH_OK) return status;
    if (received != sizeof(desc) || desc[1] != DESC_HUB || !desc[2]) return XUH_ERR_PROTOCOL;
    if (desc[2] > XUH_HUB_MAX_PORTS) return XUH_ERR_NO_RESOURCE;
    hub->portCount = desc[2];
    hub->characteristics = (uint16_t)(desc[3] | (desc[4] << 8));
    hub->busCurrent = desc[6];

    for (unsigned port = 1; port <= hub->portCount; port++) {
        status = set_port_feature(hub, port, FEATURE_POWER);
        if (status != XUH_OK) return status;
    }
    /* bPwrOn2PwrGood is in units of 2 ms */
    wait_ticks(desc[5] * 200000u + XUH_HUB_CONNECT_TICKS);

    /* The devices that are there now have had their time to connect. Clear
     * their reports, so that a connection report after this is a new device. */
    for (unsigned port = 1; port <= hub->portCount; port++) {
        unsigned portStatus, change;
        status = XUH_Hub_GetPortStatus(hub, port, &portStatus, &change);
        if (status == XUH_OK) status = XUH_Hub_ClearPortChanges(hub, port, change);
        if (status != XUH_OK) return status;
    }
    /* A device can have connected only a moment before its report was
     * cleared, and XUH_Hub_EnumeratePort() resets a port with no report at
     * once. So wait the time again: a connection with no report after it has
     * then been stable for that time, and one that changed has a report,
     * which makes XUH_Hub_EnumeratePort() wait for it. */
    wait_ticks(XUH_HUB_CONNECT_TICKS);
    return XUH_OK;
}

XUH_Status XUH_Hub_GetPortStatus(XUH_Hub *hub, unsigned port, unsigned *status, unsigned *change)
{
    uint8_t data[4];
    unsigned received;

    *status = *change = 0;
    if (!port || port > hub->portCount) return XUH_ERR_PROTOCOL;
    XUH_Status result = XUH_Host_ControlIn(hub->host, PORT_IN, REQ_GET_STATUS, 0, port,
                                           data, sizeof(data), &received);
    if (result != XUH_OK) return result;
    if (received != sizeof(data)) return XUH_ERR_PROTOCOL;
    *status = data[0] | ((unsigned)data[1] << 8);
    *change = data[2] | ((unsigned)data[3] << 8);
    return XUH_OK;
}

XUH_Status XUH_Hub_ClearPortChanges(XUH_Hub *hub, unsigned port, unsigned change)
{
    static const uint8_t features[] = {FEATURE_C_CONNECTION, FEATURE_C_ENABLE, FEATURE_C_SUSPEND,
                                       FEATURE_C_OVER_CURRENT, FEATURE_C_RESET};

    if (!port || port > hub->portCount) return XUH_ERR_PROTOCOL;
    for (unsigned bit = 0; bit < sizeof(features); bit++) {
        if (!(change & (1u << bit))) continue;
        XUH_Status status = clear_port_feature(hub, port, features[bit]);
        if (status != XUH_OK) return status;
    }
    return XUH_OK;
}

/* Reset the port and wait until the hub has completed the reset. */
static XUH_Status reset_port(XUH_Hub *hub, unsigned port, unsigned *portStatus)
{
    unsigned change;
    XUH_Status status;

    /* The hub enables the port at the end of the reset, with a device that
     * answers at address 0. Until the driver has seen that end, no other
     * port can be reset: see disable_port(). */
    hub->enabledPort = (uint8_t)port;
    status = set_port_feature(hub, port, FEATURE_RESET);
    for (unsigned poll = 0; status == XUH_OK && poll < RESET_POLLS; poll++) {
        wait_ticks(XUH_HUB_RESET_POLL_TICKS);
        status = XUH_Hub_GetPortStatus(hub, port, portStatus, &change);
        if (status != XUH_OK) break;
        if (!(*portStatus & XUH_HUB_PORT_CONNECTION) || (change & XUH_HUB_CHANGE_CONNECTION))
        {
            /* The device left during the reset, or left and came back: the
             * hub does not then report the end of the reset. Leave the
             * connection report. The hub then reports the port again, and
             * the next call for the port waits for a stable connection: a
             * clear here could remove the report of a device that comes
             * back just before it. */
            hub->enabledPort = 0;
            status = XUH_Hub_ClearPortChanges(hub, port, change & ~(unsigned)XUH_HUB_CHANGE_CONNECTION);
            return status == XUH_OK ? XUH_ERR_DISCONNECTED : status;
        }
        if ((change & XUH_HUB_CHANGE_RESET) && !(*portStatus & XUH_HUB_PORT_RESET))
        {
            hub->enabledPort = 0;
            return XUH_Hub_ClearPortChanges(hub, port, change);
        }
    }
    return status == XUH_OK ? XUH_ERR_TIMEOUT : status;
}

/* Take hub->enabledPort off the bus: a port that could not be disabled, or
 * one whose reset the driver did not see end, because a request failed
 * during it. A hub can enable a port at the end of its reset also when a
 * request to disable it came during the reset. So wait for that end first. */
static XUH_Status disable_port(XUH_Hub *hub)
{
    unsigned port = hub->enabledPort, portStatus, change;
    XUH_Status status;

    for (unsigned poll = 0;; poll++)
    {
        status = XUH_Hub_GetPortStatus(hub, port, &portStatus, &change);
        if (status != XUH_OK) return status;
        if (!(portStatus & XUH_HUB_PORT_RESET)) break;
        if (poll >= RESET_POLLS) return XUH_ERR_TIMEOUT;
        wait_ticks(XUH_HUB_RESET_POLL_TICKS);
    }
    status = clear_port_feature(hub, port, FEATURE_ENABLE);
    if (status != XUH_OK) return status;
    hub->enabledPort = 0;
    /* The report of the end of that reset. The connection report stays. */
    return XUH_Hub_ClearPortChanges(hub, port, change & ~(unsigned)XUH_HUB_CHANGE_CONNECTION);
}

XUH_Status XUH_Hub_EnumeratePort(XUH_Hub *hub, unsigned port, XUH_Host *child, XUH_Device *device)
{
    unsigned portStatus, change;
    XUH_Status status;

    memset(device, 0, sizeof(*device));
    if (!port || port > hub->portCount) return XUH_ERR_PROTOCOL;
    /* A port that could not be disabled, or whose reset has no known end,
     * can have a device that answers at address 0: no other port can be
     * reset before that is done. */
    if (hub->enabledPort)
    {
        status = disable_port(hub);
        if (status != XUH_OK) return status;
    }
    status = XUH_Hub_GetPortStatus(hub, port, &portStatus, &change);
    if (status != XUH_OK) return status;
    if (!(portStatus & XUH_HUB_PORT_CONNECTION))
    {
        /* No device. Clear the reports and read the status again: a device
         * that connected between the read and the clear has no report now,
         * and no later call would find that it is new. */
        status = XUH_Hub_ClearPortChanges(hub, port, change);
        if (status == XUH_OK) status = XUH_Hub_GetPortStatus(hub, port, &portStatus, &change);
        if (status != XUH_OK)
        {
            /* A device can be there now, with its report cleared: the next
             * call has no report then, and must not reset the port before
             * the connection had its time */
            wait_ticks(XUH_HUB_CONNECT_TICKS);
            return status;
        }
        if (!(portStatus & XUH_HUB_PORT_CONNECTION)) return XUH_ERR_DISCONNECTED;
        change |= XUH_HUB_CHANGE_CONNECTION;
    }
    if (change & XUH_HUB_CHANGE_CONNECTION) {
        /* A new connection: give it time to become stable before the reset.
         * If it changes again in that time, leave the report, so that the
         * hub reports the port again. */
        status = XUH_Hub_ClearPortChanges(hub, port, change);
        /* Wait also when a clear failed. The connection report can be
         * cleared already: the next call then has no report, and must not
         * reset the port before the connection had its time. */
        wait_ticks(XUH_HUB_CONNECT_TICKS);
        if (status != XUH_OK) return status;
        status = XUH_Hub_GetPortStatus(hub, port, &portStatus, &change);
        if (status != XUH_OK) return status;
        if (!(portStatus & XUH_HUB_PORT_CONNECTION) || (change & XUH_HUB_CHANGE_CONNECTION))
            return XUH_ERR_DISCONNECTED;
    }

    /* A device can give no answer after its port reset, for example one
     * that was in use when the host started again. A new port reset
     * recovers it. So reset the port and try again, with a longer wait
     * each time, when the enumeration itself fails. */
    for (unsigned attempt = 1;; attempt++) {
        int tried = 0;
        if (attempt > 1)
        {
            /* The device can have left and come back during the try that
             * failed. Its connection is then not stable: no reset. The
             * report stays, so that the next call waits. */
            status = XUH_Hub_GetPortStatus(hub, port, &portStatus, &change);
            if (status == XUH_OK && (!(portStatus & XUH_HUB_PORT_CONNECTION) ||
                                     (change & XUH_HUB_CHANGE_CONNECTION)))
            {
                status = XUH_ERR_DISCONNECTED;
            }
            if (status != XUH_OK) break;
        }
        status = reset_port(hub, port, &portStatus);
        if (status == XUH_OK) {
            unsigned high = (portStatus & XUH_HUB_PORT_HIGH_SPEED) != 0;
            if (!(portStatus & XUH_HUB_PORT_CONNECTION)) {
                status = XUH_ERR_DISCONNECTED;
            } else if (!(portStatus & XUH_HUB_PORT_ENABLE)) {
                status = XUH_ERR_IO;
            } else if ((portStatus & XUH_HUB_PORT_LOW_SPEED) || (high && hub->speed != XUH_SPEED_HIGH)) {
                status = XUH_ERR_UNSUPPORTED;
            } else {
                wait_ticks(XUH_HUB_RESET_RECOVERY_TICKS * attempt);
                /* A full-speed device behind a high-speed hub: the hub
                 * makes its transactions */
                status = high || hub->speed != XUH_SPEED_HIGH
                             ? XUH_Host_EnumerateChild(hub->host, child, device)
                             : XUH_Host_EnumerateSplitChild(hub->host, child, device, hub->address, port);
                tried = 1;
            }
        }
        if (status == XUH_OK || !tried || status == XUH_ERR_NO_RESOURCE ||
            status == XUH_ERR_UNSUPPORTED || attempt >= XUH_HUB_ENUMERATE_ATTEMPTS)
            break;
    }
    /* A port that stays enabled has a device that can answer at address 0,
     * or at the address that it was given: take it off the bus. A port
     * whose reset has no known end is for the next call: a request to
     * disable it now could come before the hub enables it. */
    if (status != XUH_OK && !hub->enabledPort && clear_port_feature(hub, port, FEATURE_ENABLE) != XUH_OK)
    {
        hub->enabledPort = (uint8_t)port;
    }
    return status;
}

XUH_Status XUH_Hub_WaitForChange(XUH_Hub *hub, unsigned ticks, unsigned *ports)
{
    int result;

    *ports = 0;
    if (!hub->statusIn) {
        if (!hub->statusAddress) return XUH_ERR_UNSUPPORTED;
        XUH_Ep ep;
        XUH_Status status = XUH_Host_ClaimEndpoint(hub->host, hub->statusAddress, &ep);
        if (status != XUH_OK) return status;
        if (XUH_ConfigureInterruptEndpoint(ep, hub->statusInterval)) return XUH_ERR_PROTOCOL;
        hub->statusIn = ep;
    }
    if (!hub->statusActive) {
        result = XUH_InTransfer_Start(hub->statusIn, (unsigned char *)hub->statusData);
        if (result < 0) return XUH_Host_TransferStatus(result);
        hub->statusActive = 1;
    }
    if (!XUH_InTransfer_WaitFor(hub->statusIn, ticks, &result)) return XUH_ERR_TIMEOUT;
    hub->statusActive = 0;
    if (result < 0) return XUH_Host_TransferStatus(result);
    /* One bit for the hub and one for each port, in whole bytes. A shorter
     * report, which can have no byte at all, does not have each port. */
    if ((unsigned)result < (hub->portCount + 8u) / 8u)
    {
        return XUH_ERR_PROTOCOL;
    }
    const uint8_t *data = (const uint8_t *)hub->statusData;
    for (int i = 0; i < result && i < 4; i++) *ports |= (unsigned)data[i] << (8 * i);
    return XUH_OK;
}

/* Declared in xuh_host.h: its usual caller has no hub. It is here so that the
 * host core does not depend on the hub driver. */
XUH_Status XUH_Host_WaitForClass(XUH_Host *host, XUH_Host *child, XUH_Device *device,
                                 int classCode, int subClass, int protocol, XUH_Host **context)
{
    XUH_Hub hub;
    XUH_Device behind;
    XUH_Status failure = XUH_ERR_UNSUPPORTED;
    XUH_Status status = XUH_Host_WaitForDevice(host, device);

    *context = host;
    if (status != XUH_OK || XUH_Device_FindInterface(device, classCode, subClass, protocol) >= 0)
    {
        return status;
    }
    /* Not that class: XUH_ERR_UNSUPPORTED from here if it is not a hub */
    status = XUH_Hub_Open(&hub, host, device);
    if (status != XUH_OK)
    {
        return status;
    }
    for (unsigned port = 1; port <= hub.portCount; port++)
    {
        /* XUH_Hub_EnumeratePort() clears its result first, also for a port
         * with no device: so not into `device` */
        status = XUH_Hub_EnumeratePort(&hub, port, child, &behind);
        if (status == XUH_OK)
        {
            *device = behind;
            if (XUH_Device_FindInterface(device, classCode, subClass, protocol) >= 0)
            {
                *context = child;
                return XUH_OK;
            }
        }
        else if (status != XUH_ERR_DISCONNECTED && status != XUH_ERR_UNSUPPORTED &&
                 failure == XUH_ERR_UNSUPPORTED)
        {
            /* A fault, not a port with no device or with a device that the
             * library cannot use. That device can be the wanted one: the
             * fault is the result if no other port has such a device. */
            failure = status;
        }
    }
    return failure;
}
