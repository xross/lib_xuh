/* USB host core: device enumeration and control transfers.
 *
 * C API. Use it on the same tile as XUH_Manager(): an endpoint handle is a
 * tile-local pointer. Use a host context from one task at a time. The
 * contexts of different devices on one bus can be used from different tasks:
 * see XUH_Host_EnumerateChild().
 *
 *     XUH_Host host;
 *     XUH_Device device;
 *     XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], n_out - 1, &c_in[1], n_in - 1);
 *     if (XUH_Host_WaitForDevice(&host, &device) == XUH_OK) {
 *         // Inspect device.interfaces[], or offer it to a class driver such
 *         // as XUH_Msc_Open().
 *     }
 */
#ifndef XUH_HOST_H_
#define XUH_HOST_H_

#include <stdint.h>
#include "xuh.h"
#include "xuh_config.h"

/* Result of host and class driver calls. XUH_Host_TransferStatus() maps
 * ISO CRC and size errors to XUH_ERR_IO. The disconnection of a device is
 * not yet detected by the transfers. */
typedef enum {
    XUH_OK = 0,
    XUH_ERR_PROTOCOL,     /* Malformed or short descriptor or reply */
    XUH_ERR_NO_RESOURCE,  /* No free channel slot, or a buffer limit exceeded */
    XUH_ERR_UNSUPPORTED,  /* Valid, but not something this library handles */
    XUH_ERR_IO,           /* A transfer or command failed */
    XUH_ERR_TIMEOUT,      /* No response from the device */
    XUH_ERR_STALL,        /* The device answered STALL */
    XUH_ERR_DISCONNECTED  /* No device on a hub port. Otherwise reserved */
} XUH_Status;

/* bmAttributes transfer type of an endpoint */
#define XUH_EP_TYPE_MASK        0x03
#define XUH_EP_TYPE_CONTROL     0x00
#define XUH_EP_TYPE_ISOCHRONOUS 0x01
#define XUH_EP_TYPE_BULK        0x02
#define XUH_EP_TYPE_INTERRUPT   0x03
/* Direction bit of bEndpointAddress and of bmRequestType */
#define XUH_DIR_IN              0x80
/* bmAttributes of a configuration: the device has its own power supply */
#define XUH_CONFIG_SELF_POWERED 0x40

typedef struct {
    uint8_t address;        /* bEndpointAddress, including the direction bit */
    uint8_t attributes;     /* bmAttributes */
    uint16_t maxPacketSize; /* wMaxPacketSize */
    uint8_t interval;       /* bInterval */
} XUH_EndpointInfo;

typedef struct {
    uint8_t number;         /* bInterfaceNumber */
    uint8_t alternate;      /* bAlternateSetting */
    uint8_t classCode;      /* bInterfaceClass */
    uint8_t subClass;       /* bInterfaceSubClass */
    uint8_t protocol;       /* bInterfaceProtocol */
    uint8_t endpointCount;  /* Entries used in endpoints[] */
    XUH_EndpointInfo endpoints[XUH_MAX_ENDPOINTS_PER_INTERFACE];
} XUH_InterfaceInfo;

/* An enumerated device: addressed and in its first configuration. */
typedef struct {
    uint16_t vendorId, productId, bcdDevice;
    uint8_t deviceClass, deviceSubClass, deviceProtocol;
    uint8_t address;
    uint8_t maxPacketSize0;
    uint8_t configurationValue;
    uint8_t attributes;     /* bmAttributes of the configuration */
    uint8_t maxPower;       /* bMaxPower: the bus current that it takes, in units of 2 mA */
    /* Entries used in interfaces[], one for each interface descriptor in the
     * configuration (so one for each alternate setting). Interface and
     * endpoint descriptors beyond the configured limits are not recorded. */
    uint8_t interfaceCount;
    XUH_InterfaceInfo interfaces[XUH_MAX_INTERFACES];
    uint8_t speed;          /* XUH_SPEED_HIGH or XUH_SPEED_FULL */
} XUH_Device;

/* What the library is doing on the bus, as reported to the application's
 * activity callback. Every activity is followed by IDLE or ERROR when it ends. */
typedef enum {
    XUH_ACTIVITY_IDLE = 0,   /* The last activity finished */
    XUH_ACTIVITY_ERROR,      /* The last activity failed */
    XUH_ACTIVITY_ENUMERATE,  /* Enumerating a newly attached device */
    XUH_ACTIVITY_MSC_OPEN,   /* Bringing up a mass storage device */
    XUH_ACTIVITY_MSC_READ    /* Reading blocks from a mass storage device */
} XUH_Activity;

#ifndef __XC__

/* Put this before the definition of an activity callback, so that the tools
 * can account for its stack. */
#define XUH_ACTIVITY_CALLBACK __attribute__((fptrgroup("xuh_activity")))

typedef void (*XUH_ActivityCallback)(XUH_Activity activity);

/* Host context: one for each device. Treat the fields as private. The
 * context of the first device on the bus has the channel slots. */
typedef struct XUH_Host {
    XUH_Ep ep0Out, ep0In;
    XUH_Ep out[XUH_MAX_DATA_EPS], in[XUH_MAX_DATA_EPS];
    uint8_t outCount, inCount;
    uint8_t outClaimed, inClaimed; /* One bit per slot */
    /* Of each claimed slot: the address of its device in bits 8 to 14, and
     * the address of its endpoint */
    uint16_t outOwner[XUH_MAX_DATA_EPS], inOwner[XUH_MAX_DATA_EPS];
    uint8_t maxPacketSize0;
    uint8_t enumerated;            /* An enumeration was started */
    uint8_t configured;            /* It was successful */
    uint8_t address;               /* Of this device, or 0 before it has one */
    uint8_t children;              /* Addresses given by XUH_Host_EnumerateChild() */
    uint8_t hubAddress, hubPort;   /* Of the hub that makes split transactions for this device, or 0 */
    uint32_t usedEndpoints;        /* Endpoints that had a slot: OUT in bits 0 to 15, IN in 16 to 31 */
    struct XUH_Host *bus;          /* The context that has the slots, or NULL if this one has */
    unsigned lock;                 /* Lock resource for the slots, or 0 while one device uses them */
    XUH_ACTIVITY_CALLBACK XUH_ActivityCallback activity;
} XUH_Host;

/* Take the channel ends that connect this task to XUH_Manager(): one OUT and
 * one IN for the default control endpoint, and up to XUH_MAX_DATA_EPS further
 * slots in each direction for class drivers to claim. Any slots beyond that
 * limit are left unused. */
void XUH_Host_Init(XUH_Host *host, chanend c_ep0_out, chanend c_ep0_in,
                   chanend c_out[], unsigned n_out, chanend c_in[], unsigned n_in);

/* Have `callback` called as the library starts and finishes each activity on
 * the bus, for example to drive an activity LED. It runs in the task that
 * called the library and must not call back into it. NULL, the default,
 * disables it. Call after XUH_Host_Init(). */
void XUH_Host_SetActivityCallback(XUH_Host *host, XUH_ActivityCallback callback);

/* Report an activity to the application's callback. For class drivers. */
void XUH_Host_ReportActivity(XUH_Host *host, XUH_Activity activity);

/* Wait for a device, then enumerate it: read its device and configuration
 * descriptors, give it an address and select its first configuration.
 * Describes the device and every recorded interface and endpoint in `device`.
 * Does not bind any data endpoint and does not interpret the device class.
 *
 * Blocks until a device is attached. The transport detects a device once,
 * after reset, so this can be called once: a later call returns
 * XUH_ERR_UNSUPPORTED until the transport can report disconnection. */
XUH_Status XUH_Host_WaitForDevice(XUH_Host *host, XUH_Device *device);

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
 * The ports after it are not reset. The hub driver does the work behind a
 * hub, but its hub structure is not kept: an application that needs more
 * than one device behind the hub, or the hub itself, uses XUH_Hub_Open() and
 * the other calls in xuh_hub.h.
 * Returns XUH_ERR_UNSUPPORTED if no device has such an interface. If the
 * enumeration of a device behind the hub failed, and no other device has such
 * an interface, the result is the status of the first such failure: that
 * device can be the wanted one. In both cases `device` describes the last
 * device that was enumerated with success, which is the hub if there was no
 * other. The function has an XUH_Device on its stack. */
XUH_Status XUH_Host_WaitForClass(XUH_Host *host, XUH_Host *child, XUH_Device *device,
                                 int classCode, int subClass, int protocol, XUH_Host **context);

/* Enumerate one more device on the bus, as XUH_Host_WaitForDevice() does for
 * the first: the device that has address 0, which is the one on the hub port
 * that was reset last. `parent` is the context of a device that is already
 * on the bus: the first device, or another child. `child` becomes the context
 * of the new device, for the control transfer functions,
 * XUH_Host_ClaimEndpoint() and the class drivers. The device gets the next
 * address after XUH_DEVICE_ADDRESS.
 *
 * The devices on a bus share the channel slots given to XUH_Host_Init():
 * - Control transfers use the same two control slots, so they are made one
 *   at a time. A control transfer waits while another device has one in
 *   progress.
 * - XUH_Host_ClaimEndpoint() takes a slot from the same pool for each device.
 *
 * The caller resets the hub port and waits the reset recovery time first.
 * Only one device can have address 0, so reset the next port only after this
 * call returns. The device must have the speed of the first device: for a
 * full-speed device behind a high-speed hub, use
 * XUH_Host_EnumerateSplitChild(). A low-speed device is not supported.
 * `child` has the activity callback of the first device.
 *
 * Make the first call from the task that uses the context of the first
 * device. Other tasks on the tile can then use the contexts of the children.
 * The first call takes one lock resource and keeps it.
 *
 * Returns XUH_ERR_UNSUPPORTED if the first device was not enumerated with
 * success, and XUH_ERR_NO_RESOURCE if no lock or address is free. */
XUH_Status XUH_Host_EnumerateChild(XUH_Host *parent, XUH_Host *child, XUH_Device *device);

/* As XUH_Host_EnumerateChild(), for a full-speed device behind a high-speed
 * hub. All transfers to the device are split transactions, which the hub at
 * `hubAddress` makes on its port `hubPort`: the control transfers, and the
 * transfers on each slot that XUH_Host_ClaimEndpoint() gives for the device.
 * For an interrupt IN endpoint, call XUH_ConfigureInterruptEndpoint() on the
 * slot after the claim, which is then necessary. Interrupt OUT and ISO
 * endpoints of the device are not supported. See XUH_ConfigureSplit() for
 * the other limits. `device->speed` is XUH_SPEED_FULL. Returns
 * XUH_ERR_UNSUPPORTED also if the first device is not high speed. */
XUH_Status XUH_Host_EnumerateSplitChild(XUH_Host *parent, XUH_Host *child, XUH_Device *device,
                                        unsigned hubAddress, unsigned hubPort);

/* Index in device->interfaces[] of the first interface with this class,
 * subclass and protocol, or -1. A negative subclass or protocol matches any. */
int XUH_Device_FindInterface(const XUH_Device *device, int classCode, int subClass,
                             int protocol);

/* Bind a free channel slot to an endpoint address (direction bit included)
 * of the device of `host`, and return its handle. Slots stay claimed until
 * XUH_Host_ReleaseEndpoint() or the next XUH_Host_WaitForDevice().
 *
 * A new slot starts with the data toggle DATA0. If the endpoint had a slot
 * before, the device can expect DATA1: it would then drop the next OUT packet
 * and still acknowledge it. So for such an endpoint this call first sends
 * ClearFeature(ENDPOINT_HALT) to the device, which sets the data toggle of
 * the endpoint to DATA0 too, and returns the status of that request if it
 * fails. A STALL is not a failure: an endpoint with no data toggle, as an
 * ISO endpoint, has no such feature.
 *
 * Returns XUH_ERR_NO_RESOURCE if no slot is free, and XUH_ERR_PROTOCOL for
 * an address that is not an endpoint address, for endpoint 0 of a child and
 * for an endpoint that has a slot now. In these cases no request goes to
 * the device. */
XUH_Status XUH_Host_ClaimEndpoint(XUH_Host *host, unsigned address, XUH_Ep *ep);

/* Give back a slot that XUH_Host_ClaimEndpoint() returned, so that it can be
 * claimed again, for this or another device on the bus. The slot must have
 * no transfer. Returns XUH_ERR_PROTOCOL if `ep` is not a slot that the device
 * of `host` has now. */
XUH_Status XUH_Host_ReleaseEndpoint(XUH_Host *host, XUH_Ep ep);

/* Control transfer with a device-to-host data stage. Receives up to `length`
 * bytes (the wLength sent) into `buffer`, which needs no particular alignment,
 * and stores the number received in `*received` if it is not NULL. A device may
 * return fewer bytes than requested. */
XUH_Status XUH_Host_ControlIn(XUH_Host *host, unsigned requestType, unsigned request,
                              unsigned value, unsigned index,
                              uint8_t *buffer, unsigned length, unsigned *received);

/* Control transfer with a host-to-device data stage of `length` bytes from
 * `buffer`, which needs no particular alignment. */
XUH_Status XUH_Host_ControlOut(XUH_Host *host, unsigned requestType, unsigned request,
                               unsigned value, unsigned index,
                               const uint8_t *buffer, unsigned length);

/* Control transfer with no data stage. */
XUH_Status XUH_Host_ControlNoData(XUH_Host *host, unsigned requestType, unsigned request,
                                  unsigned value, unsigned index);

/* The XUH_Status for a result of XUH_InTransfer(), XUH_OutTransfer() or
 * XUH_SetupTransfer(): XUH_OK for a non-negative result. For class drivers. */
XUH_Status XUH_Host_TransferStatus(int result);

#endif /* __XC__ */
#endif
