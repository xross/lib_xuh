#include <string.h>
#include <xcore/hwtimer.h>
#include <xcore/lock.h>

#include "xuh_host.h"

#define XUH_WORD_ALIGNED __attribute__((aligned(4)))

enum {
    REQ_CLEAR_FEATURE = 1,
    REQ_SET_ADDRESS = 5,
    REQ_GET_DESCRIPTOR = 6,
    REQ_SET_CONFIGURATION = 9,

    DESC_DEVICE = 1,
    DESC_CONFIGURATION = 2,
    DESC_INTERFACE = 4,
    DESC_ENDPOINT = 5,

    DEVICE_DESC_BYTES = 18,
    CONFIG_HEADER_BYTES = 9,
    INTERFACE_DESC_BYTES = 9,
    ENDPOINT_DESC_BYTES = 7,

    EP0_PACKET_MAX = 64,

    LAST_ADDRESS = 127,

    /* Reference clock ticks (100 MHz) */
    SET_ADDRESS_RECOVERY_TICKS = 200000 /* 2 ms */
};

static void wait_ticks(unsigned ticks)
{
    hwtimer_t timer = hwtimer_alloc();
    hwtimer_delay(timer, ticks);
    hwtimer_free(timer);
}

static unsigned read_le16(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static void compose_setup(uint8_t setup[8], unsigned requestType, unsigned request,
                          unsigned value, unsigned index, unsigned length)
{
    setup[0] = (uint8_t)requestType;
    setup[1] = (uint8_t)request;
    setup[2] = (uint8_t)value;
    setup[3] = (uint8_t)(value >> 8);
    setup[4] = (uint8_t)index;
    setup[5] = (uint8_t)(index >> 8);
    setup[6] = (uint8_t)length;
    setup[7] = (uint8_t)(length >> 8);
}

/* The context that has the channel slots, the lock and the next address */
static XUH_Host *bus_of(XUH_Host *host)
{
    return host->bus ? host->bus : host;
}

/* While one device uses the slots there is no lock, and the control slots
 * have the default device address. With more devices, a control transfer has
 * the control slots for its three stages, and gives them its device address. */
static XUH_Status control_begin(XUH_Host *host)
{
    XUH_Host *bus = bus_of(host);
    if (!bus->lock) return XUH_OK;
    lock_acquire(bus->lock);
    if (XUH_BindSlot(bus->ep0Out, host->address, 0x00) ||
        XUH_BindSlot(bus->ep0In, host->address, XUH_DIR_IN) ||
        (host->hubPort && (XUH_ConfigureSplit(bus->ep0Out, host->hubAddress, host->hubPort) ||
                           XUH_ConfigureSplit(bus->ep0In, host->hubAddress, host->hubPort)))) {
        lock_release(bus->lock);
        return XUH_ERR_IO;
    }
    return XUH_OK;
}

static XUH_Status control_end(XUH_Host *host, XUH_Status status)
{
    XUH_Host *bus = bus_of(host);
    if (bus->lock) lock_release(bus->lock);
    return status;
}

void XUH_Host_Init(XUH_Host *host, chanend c_ep0_out, chanend c_ep0_in,
                   chanend c_out[], unsigned n_out, chanend c_in[], unsigned n_in)
{
    memset(host, 0, sizeof(*host));
    host->maxPacketSize0 = EP0_PACKET_MAX;
    host->ep0Out = XUH_InitEp(c_ep0_out);
    for (unsigned i = 0; i < n_out && i < XUH_MAX_DATA_EPS; i++)
        host->out[host->outCount++] = XUH_InitEp(c_out[i]);
    host->ep0In = XUH_InitEp(c_ep0_in);
    for (unsigned i = 0; i < n_in && i < XUH_MAX_DATA_EPS; i++)
        host->in[host->inCount++] = XUH_InitEp(c_in[i]);
}

void XUH_Host_SetActivityCallback(XUH_Host *host, XUH_ActivityCallback callback)
{
    host->activity = callback;
}

void XUH_Host_ReportActivity(XUH_Host *host, XUH_Activity activity)
{
    if (host->activity) host->activity(activity);
}

XUH_Status XUH_Host_TransferStatus(int result)
{
    if (result >= 0) return XUH_OK;
    switch (result) {
    case XUH_XFER_ERR_TIMEOUT: return XUH_ERR_TIMEOUT;
    case XUH_XFER_ERR_STALL: return XUH_ERR_STALL;
    case XUH_XFER_ERR_PROTOCOL: return XUH_ERR_PROTOCOL;
    default: return XUH_ERR_IO;
    }
}

static XUH_Status control_in(XUH_Host *host, unsigned requestType, unsigned request,
                             unsigned value, unsigned index,
                             uint8_t *buffer, unsigned length, unsigned *received)
{
    XUH_Host *bus = bus_of(host);
    uint8_t setup[8] XUH_WORD_ALIGNED;
    /* The transport stores whole received words, so a packet can run a few
     * bytes past its payload. Receive here and copy only the payload out. */
    uint8_t packet[EP0_PACKET_MAX + 8] XUH_WORD_ALIGNED;
    unsigned total = 0;
    int result;

    compose_setup(setup, requestType, request, value, index, length);
    result = XUH_SetupTransfer(bus->ep0Out, setup);
    if (result < 0) return XUH_Host_TransferStatus(result);

    /* Data stage: packets until the requested length or a short packet. */
    while (total < length) {
        int count = XUH_InTransfer(bus->ep0In, packet);
        if (count < 0) return XUH_Host_TransferStatus(count);
        if ((unsigned)count > host->maxPacketSize0) return XUH_ERR_IO;
        unsigned copy = (unsigned)count < length - total ? (unsigned)count : length - total;
        memcpy(buffer + total, packet, copy);
        total += copy;
        if ((unsigned)count < host->maxPacketSize0) break;
    }

    /* Status stage: zero-length OUT */
    result = XUH_OutTransfer(bus->ep0Out, setup, 0);
    if (result < 0) return XUH_Host_TransferStatus(result);
    if (received) *received = total;
    return XUH_OK;
}

XUH_Status XUH_Host_ControlIn(XUH_Host *host, unsigned requestType, unsigned request,
                              unsigned value, unsigned index,
                              uint8_t *buffer, unsigned length, unsigned *received)
{
    if (received) *received = 0;
    XUH_Status status = control_begin(host);
    if (status != XUH_OK) return status;
    return control_end(host, control_in(host, requestType, request, value, index,
                                        buffer, length, received));
}

static XUH_Status control_out(XUH_Host *host, unsigned requestType, unsigned request,
                              unsigned value, unsigned index,
                              const uint8_t *buffer, unsigned length)
{
    XUH_Host *bus = bus_of(host);
    uint8_t setup[8] XUH_WORD_ALIGNED;
    /* Sent from here, as the transport needs a word-aligned buffer. Also
     * receives the status stage. */
    uint8_t packet[EP0_PACKET_MAX + 8] XUH_WORD_ALIGNED;
    unsigned sent = 0;
    int result;

    compose_setup(setup, requestType, request, value, index, length);
    result = XUH_SetupTransfer(bus->ep0Out, setup);
    if (result < 0) return XUH_Host_TransferStatus(result);

    /* Data stage: wLength is known, so no zero-length packet follows a
     * whole number of full packets. */
    while (sent < length) {
        unsigned count = length - sent < host->maxPacketSize0 ? length - sent
                                                              : host->maxPacketSize0;
        memcpy(packet, buffer + sent, count);
        result = XUH_OutTransfer(bus->ep0Out, packet, count);
        if (result < 0) return XUH_Host_TransferStatus(result);
        sent += count;
    }

    /* Status stage: zero-length IN */
    result = XUH_InTransfer(bus->ep0In, packet);
    return result < 0 ? XUH_Host_TransferStatus(result) : XUH_OK;
}

XUH_Status XUH_Host_ControlOut(XUH_Host *host, unsigned requestType, unsigned request,
                               unsigned value, unsigned index,
                               const uint8_t *buffer, unsigned length)
{
    if (requestType & XUH_DIR_IN) return XUH_ERR_PROTOCOL;
    XUH_Status status = control_begin(host);
    if (status != XUH_OK) return status;
    return control_end(host, control_out(host, requestType, request, value, index,
                                         buffer, length));
}

static XUH_Status control_no_data(XUH_Host *host, unsigned requestType, unsigned request,
                                  unsigned value, unsigned index)
{
    XUH_Host *bus = bus_of(host);
    uint8_t setup[8] XUH_WORD_ALIGNED;
    uint8_t packet[EP0_PACKET_MAX + 8] XUH_WORD_ALIGNED;
    int result;

    compose_setup(setup, requestType, request, value, index, 0);
    result = XUH_SetupTransfer(bus->ep0Out, setup);
    if (result < 0) return XUH_Host_TransferStatus(result);
    /* Status stage: zero-length IN */
    result = XUH_InTransfer(bus->ep0In, packet);
    return result < 0 ? XUH_Host_TransferStatus(result) : XUH_OK;
}

XUH_Status XUH_Host_ControlNoData(XUH_Host *host, unsigned requestType, unsigned request,
                                  unsigned value, unsigned index)
{
    XUH_Status status = control_begin(host);
    if (status != XUH_OK) return status;
    return control_end(host, control_no_data(host, requestType, request, value, index));
}

XUH_Status XUH_Host_ClaimEndpoint(XUH_Host *host, unsigned address, XUH_Ep *ep)
{
    XUH_Host *bus = bus_of(host);
    int in = (address & XUH_DIR_IN) != 0;
    unsigned count = in ? bus->inCount : bus->outCount;
    uint8_t *claimed = in ? &bus->inClaimed : &bus->outClaimed;
    uint16_t *owners = in ? bus->inOwner : bus->outOwner;
    uint16_t owner = (uint16_t)(((unsigned)host->address << 8) | (address & 0xffu));
    uint32_t used = 1u << ((address & 0x0fu) + (in ? 16u : 0u));
    unsigned index = count;
    int duplicate = 0;
    XUH_Status status = XUH_OK;

    /* An address with reserved bits, and endpoint 0 of a child, which has
     * the shared control slots: refuse them before a slot is taken or a
     * request goes to the device */
    if ((address & ~0x8fu) || (host != bus && !(address & 0x0fu)))
    {
        return XUH_ERR_PROTOCOL;
    }
    /* Take a free slot first, so that no request goes to the device when
     * there is none. An endpoint that has a slot gets no second one: the
     * request below would give its device a data toggle that the slot in
     * use does not have. */
    if (bus->lock) lock_acquire(bus->lock);
    for (unsigned i = 0; i < count; i++)
    {
        if (!(*claimed & (1u << i)))
        {
            if (index == count) index = i;
        }
        else if (owners[i] == owner)
        {
            duplicate = 1;
        }
    }
    if (!duplicate && index < count)
    {
        *claimed = (uint8_t)(*claimed | (1u << index));
        owners[index] = owner;
    }
    if (bus->lock) lock_release(bus->lock);
    if (duplicate) return XUH_ERR_PROTOCOL;
    if (index == count) return XUH_ERR_NO_RESOURCE;

    XUH_Ep slot = in ? bus->in[index] : bus->out[index];
    if (host->usedEndpoints & used)
    {
        /* The endpoint had a slot before, so its data toggle in the device
         * can be DATA1. The new slot starts with DATA0. This request makes
         * the device start with DATA0 too: an endpoint recipient, and the
         * feature ENDPOINT_HALT, which is 0. A device answers STALL for an
         * endpoint with no such feature, which is one with no data toggle,
         * as an ISO endpoint: that is not a failure. */
        status = XUH_Host_ControlNoData(host, 0x02, REQ_CLEAR_FEATURE, 0, address);
        if (status == XUH_ERR_STALL) status = XUH_OK;
    }
    /* The slots of the first device follow the default device address. A
     * child's slot has the address of the child, and is not a control slot.
     * A full-speed device behind a high-speed hub has split transactions. */
    if (status == XUH_OK &&
        (host == bus ? XUH_SetEndpointAddress(slot, address)
                     : XUH_BindSlot(slot, host->address, address) ||
                       (host->hubPort && XUH_ConfigureSplit(slot, host->hubAddress, host->hubPort))))
    {
        status = XUH_ERR_PROTOCOL;
    }
    if (status != XUH_OK)
    {
        if (bus->lock) lock_acquire(bus->lock);
        *claimed = (uint8_t)(*claimed & ~(1u << index));
        if (bus->lock) lock_release(bus->lock);
        return status;
    }
    host->usedEndpoints |= used;
    *ep = slot;
    return XUH_OK;
}

XUH_Status XUH_Host_ReleaseEndpoint(XUH_Host *host, XUH_Ep ep)
{
    XUH_Host *bus = bus_of(host);
    XUH_Status status = XUH_ERR_PROTOCOL;

    /* Only the device that has the slot can give it back. A handle that a
     * device kept after it gave the slot back can be that of a slot which
     * another device has now. */
    if (bus->lock) lock_acquire(bus->lock);
    for (unsigned i = 0; i < XUH_MAX_DATA_EPS; i++) {
        if (i < bus->outCount && bus->out[i] == ep && (bus->outClaimed & (1u << i)) &&
            bus->outOwner[i] >> 8 == host->address)
        {
            bus->outClaimed = (uint8_t)(bus->outClaimed & ~(1u << i));
            status = XUH_OK;
        }
        if (i < bus->inCount && bus->in[i] == ep && (bus->inClaimed & (1u << i)) &&
            bus->inOwner[i] >> 8 == host->address)
        {
            bus->inClaimed = (uint8_t)(bus->inClaimed & ~(1u << i));
            status = XUH_OK;
        }
    }
    if (bus->lock) lock_release(bus->lock);
    return status;
}

static XUH_Status get_descriptor(XUH_Host *host, unsigned type, uint8_t *buffer,
                                 unsigned length)
{
    unsigned received;
    XUH_Status status = XUH_Host_ControlIn(host, XUH_DIR_IN, REQ_GET_DESCRIPTOR,
                                           type << 8, 0, buffer, length, &received);
    if (status != XUH_OK) return status;
    return received == length && buffer[1] == type ? XUH_OK : XUH_ERR_PROTOCOL;
}

/* Record every interface and endpoint descriptor of a configuration. Class
 * specific descriptors are skipped. */
static XUH_Status parse_configuration(XUH_Device *device, const uint8_t *config,
                                      unsigned total)
{
    XUH_InterfaceInfo *interface = NULL;
    int skipping = 0; /* In an interface that was not recorded */

    for (unsigned offset = 0; offset < total; ) {
        const uint8_t *desc = config + offset;
        unsigned length = desc[0];
        if (length < 2 || length > total - offset) return XUH_ERR_PROTOCOL;

        if (desc[1] == DESC_INTERFACE) {
            if (length < INTERFACE_DESC_BYTES) return XUH_ERR_PROTOCOL;
            skipping = device->interfaceCount == XUH_MAX_INTERFACES;
            if (!skipping) {
                interface = &device->interfaces[device->interfaceCount++];
                interface->number = desc[2];
                interface->alternate = desc[3];
                interface->classCode = desc[5];
                interface->subClass = desc[6];
                interface->protocol = desc[7];
                interface->endpointCount = 0;
            }
        } else if (desc[1] == DESC_ENDPOINT) {
            if (length < ENDPOINT_DESC_BYTES) return XUH_ERR_PROTOCOL;
            if (interface && !skipping &&
                interface->endpointCount < XUH_MAX_ENDPOINTS_PER_INTERFACE) {
                XUH_EndpointInfo *endpoint = &interface->endpoints[interface->endpointCount++];
                endpoint->address = desc[2];
                endpoint->attributes = desc[3];
                endpoint->maxPacketSize = (uint16_t)read_le16(desc + 4);
                endpoint->interval = desc[6];
            }
        }
        offset += length;
    }
    return XUH_OK;
}

/* Enumerate the device that has address 0, and give it `address`. */
static XUH_Status enumerate(XUH_Host *host, XUH_Device *device, unsigned address)
{
    uint8_t desc[DEVICE_DESC_BYTES];
    uint8_t config[XUH_CONFIG_DESC_MAX];
    XUH_Status status;

    host->address = 0;
    host->configured = 0;
    host->maxPacketSize0 = EP0_PACKET_MAX;

    /* The first eight bytes of the device descriptor give the control
     * endpoint's packet size. The device still has address 0. */
    status = get_descriptor(host, DESC_DEVICE, desc, 8);
    /* That returned, so a device is attached. */
    XUH_Host_ReportActivity(host, XUH_ACTIVITY_ENUMERATE);
    if (status != XUH_OK) return status;
    if (desc[7] != 8 && desc[7] != 16 && desc[7] != 32 && desc[7] != 64)
        return XUH_ERR_PROTOCOL;
    host->maxPacketSize0 = desc[7];

    status = XUH_Host_ControlNoData(host, 0, REQ_SET_ADDRESS, address, 0);
    if (status != XUH_OK) return status;
    host->address = (uint8_t)address;
    /* The slots of the first device follow the default device address */
    if (host == bus_of(host)) XUH_SetDeviceAddress((int)address);
    wait_ticks(SET_ADDRESS_RECOVERY_TICKS);

    status = get_descriptor(host, DESC_DEVICE, desc, DEVICE_DESC_BYTES);
    if (status != XUH_OK) return status;
    device->address = (uint8_t)address;
    device->maxPacketSize0 = host->maxPacketSize0;
    device->deviceClass = desc[4];
    device->deviceSubClass = desc[5];
    device->deviceProtocol = desc[6];
    device->vendorId = (uint16_t)read_le16(desc + 8);
    device->productId = (uint16_t)read_le16(desc + 10);
    device->bcdDevice = (uint16_t)read_le16(desc + 12);
    device->speed = (uint8_t)(host->hubPort ? XUH_SPEED_FULL : XUH_GetDeviceSpeed());

    /* The configuration descriptor header gives the length of the whole
     * configuration: every interface, endpoint and class descriptor. */
    status = get_descriptor(host, DESC_CONFIGURATION, config, CONFIG_HEADER_BYTES);
    if (status != XUH_OK) return status;
    unsigned total = read_le16(config + 2);
    if (total < CONFIG_HEADER_BYTES) return XUH_ERR_PROTOCOL;
    if (total > sizeof(config)) return XUH_ERR_NO_RESOURCE;

    status = get_descriptor(host, DESC_CONFIGURATION, config, total);
    if (status != XUH_OK) return status;
    device->configurationValue = config[5];
    device->attributes = config[7];
    device->maxPower = config[8];
    status = parse_configuration(device, config, total);
    if (status != XUH_OK) return status;

    status = XUH_Host_ControlNoData(host, 0, REQ_SET_CONFIGURATION,
                                    device->configurationValue, 0);
    if (status == XUH_OK) host->configured = 1;
    return status;
}

XUH_Status XUH_Host_WaitForDevice(XUH_Host *host, XUH_Device *device)
{
    memset(device, 0, sizeof(*device));
    /* A second call, or a call for a child, fails without using the bus:
     * not an activity. */
    if (host->enumerated || host->bus) return XUH_ERR_UNSUPPORTED;
    host->enumerated = 1;
    host->outClaimed = host->inClaimed = 0;
    host->usedEndpoints = 0; /* SET_CONFIGURATION sets each data toggle of the device to DATA0 */

    /* XUH_Manager() detects and resets the device; the first transfer
     * blocks until it has. Allow the device to settle first. */
    wait_ticks(XUH_ATTACH_SETTLE_TICKS);

    XUH_Status status = enumerate(host, device, XUH_DEVICE_ADDRESS);
    XUH_Host_ReportActivity(host, status == XUH_OK ? XUH_ACTIVITY_IDLE : XUH_ACTIVITY_ERROR);
    return status;
}

static XUH_Status enumerate_child(XUH_Host *parent, XUH_Host *child, XUH_Device *device,
                                  unsigned hubAddress, unsigned hubPort)
{
    XUH_Host *bus = bus_of(parent);

    memset(device, 0, sizeof(*device));
    if (!bus->configured) return XUH_ERR_UNSUPPORTED;
    if (!bus->lock) {
        /* Only the task of the first device uses the slots until now */
        bus->lock = lock_alloc();
        if (!bus->lock) return XUH_ERR_NO_RESOURCE;
    }

    /* An address stays in use if the enumeration fails after the device got
     * it: see below. */
    lock_acquire(bus->lock);
    unsigned address = XUH_DEVICE_ADDRESS + 1u + bus->children;
    if (address <= LAST_ADDRESS) bus->children++;
    lock_release(bus->lock);
    if (address > LAST_ADDRESS) return XUH_ERR_NO_RESOURCE;

    memset(child, 0, sizeof(*child));
    child->bus = bus;
    child->enumerated = 1;
    child->activity = bus->activity;
    child->hubAddress = (uint8_t)hubAddress;
    child->hubPort = (uint8_t)hubPort;

    XUH_Status status = enumerate(child, device, address);
    if (status != XUH_OK && !child->address) {
        /* The device did not get the address: it is free again, unless
         * another device got a later one meanwhile */
        lock_acquire(bus->lock);
        if (XUH_DEVICE_ADDRESS + bus->children == address) bus->children--;
        lock_release(bus->lock);
    }
    XUH_Host_ReportActivity(child, status == XUH_OK ? XUH_ACTIVITY_IDLE : XUH_ACTIVITY_ERROR);
    return status;
}

XUH_Status XUH_Host_EnumerateChild(XUH_Host *parent, XUH_Host *child, XUH_Device *device)
{
    return enumerate_child(parent, child, device, 0, 0);
}

XUH_Status XUH_Host_EnumerateSplitChild(XUH_Host *parent, XUH_Host *child, XUH_Device *device,
                                        unsigned hubAddress, unsigned hubPort)
{
    if (XUH_GetDeviceSpeed() != XUH_SPEED_HIGH || !hubAddress || hubAddress > LAST_ADDRESS ||
        !hubPort || hubPort > 127) {
        memset(device, 0, sizeof(*device));
        return XUH_ERR_UNSUPPORTED;
    }
    return enumerate_child(parent, child, device, hubAddress, hubPort);
}

int XUH_Device_FindInterface(const XUH_Device *device, int classCode, int subClass,
                             int protocol)
{
    for (int i = 0; i < device->interfaceCount; i++) {
        const XUH_InterfaceInfo *interface = &device->interfaces[i];
        if (interface->classCode == classCode &&
            (subClass < 0 || interface->subClass == subClass) &&
            (protocol < 0 || interface->protocol == protocol))
            return i;
    }
    return -1;
}
