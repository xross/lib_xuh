/* USB Bluetooth class driver: the HCI transport of a USB Bluetooth
 * controller (Bluetooth Core Specification, Vol 4, Part B).
 *
 * HCI commands are sent as class requests on the control endpoint, events
 * arrive on the interrupt IN endpoint, and ACL data uses the bulk endpoints.
 * This driver moves whole HCI packets; it does not interpret them beyond
 * matching a command to its completion. Isochronous (SCO) data is not
 * supported.
 *
 * C API, with the same threading rules as xuh_host.h.
 *
 *     XUH_Bt bt;
 *     if (XUH_Bt_Open(&bt, &host, &device) == XUH_OK) {
 *         uint8_t ret[XUH_BT_EVENT_MAX];
 *         unsigned retLength;
 *         XUH_Bt_Command(&bt, XUH_BT_OP_RESET, NULL, 0, ret, sizeof(ret), &retLength);
 *     }
 *
 * The application needs two IN and one OUT channel slot besides the control
 * endpoint (see XUH_Host_Init()). Diagnostics use lib_logging debug unit
 * XUH_BT: build with DEBUG_PRINT_ENABLE_XUH_BT=1 to see them.
 */
#ifndef XUH_BT_H_
#define XUH_BT_H_

#include <stdint.h>
#include "xuh_host.h"

#define XUH_BT_CLASS             0xe0 /* Wireless controller */
#define XUH_BT_SUBCLASS_RF       0x01
#define XUH_BT_PROTOCOL_BLUETOOTH 0x01

/* HCI event packet: code, parameter length and up to 255 parameter bytes */
#define XUH_BT_EVENT_MAX         257
/* HCI ACL packet held by XUH_Bt_ReadAcl(): 4-byte header and data. The
 * controller's buffer size limits it further. */
#ifndef XUH_BT_ACL_MAX
#define XUH_BT_ACL_MAX           1028
#endif
/* HCI command parameters */
#define XUH_BT_COMMAND_PARAMS_MAX 255

/* Event codes and command opcodes used by the driver and its users */
#define XUH_BT_EVT_COMMAND_COMPLETE 0x0e
#define XUH_BT_EVT_COMMAND_STATUS   0x0f
#define XUH_BT_EVT_LE_META          0x3e
#define XUH_BT_OP_RESET             0x0c03
#define XUH_BT_OP_READ_LOCAL_VERSION 0x1001
#define XUH_BT_OP_READ_BD_ADDR      0x1009

/* HCI packet types, numbered as in the UART transport (H4) */
#define XUH_BT_PACKET_COMMAND    0x01
#define XUH_BT_PACKET_ACL        0x02
#define XUH_BT_PACKET_EVENT      0x04

/* Wait forever, in place of a timeout */
#define XUH_BT_WAIT_FOREVER      0

#ifndef __XC__

/* An open controller. Treat the fields as private. */
typedef struct {
    XUH_Host *host;
    XUH_Ep eventIn, aclIn, aclOut;
    uint8_t interfaceNumber;
    uint16_t eventPacketSize, aclPacketSize;
    /* Packet being received on each IN endpoint, and whether a transfer
     * into it is armed. A wait that times out leaves the transfer armed. */
    uint8_t eventArmed, aclArmed;
    uint8_t eventPacket[64 + 4] __attribute__((aligned(4)));
    uint8_t aclPacket[64 + 4] __attribute__((aligned(4)));
    /* Partly received packets, kept across a timeout */
    uint16_t eventLength, aclLength;
    uint8_t event[XUH_BT_EVENT_MAX];
    uint8_t acl[XUH_BT_ACL_MAX];
    /* Events that arrived while XUH_Bt_Command() waited for its completion */
    unsigned eventsDropped;
} XUH_Bt;

/* Open the Bluetooth interface of an enumerated device: bind its interrupt
 * IN and bulk endpoints. Returns XUH_ERR_UNSUPPORTED, without using the bus,
 * if the device has no Bluetooth HCI interface with those endpoints; so this
 * is also the test for whether a device is a Bluetooth controller. */
XUH_Status XUH_Bt_Open(XUH_Bt *bt, XUH_Host *host, const XUH_Device *device);

/* Send an HCI command: opcode and `length` parameter bytes. Does not wait
 * for its completion. */
XUH_Status XUH_Bt_SendCommand(XUH_Bt *bt, unsigned opcode, const uint8_t *params,
                              unsigned length);

/* Receive one HCI event (code, length, parameters) into `event`, which holds
 * `size` bytes, and store its length in `*length`. An event longer than
 * `size` is truncated. Waits up to `timeoutTicks` reference clock ticks, or
 * forever for XUH_BT_WAIT_FOREVER; on XUH_ERR_TIMEOUT a partly received
 * event is kept for the next call. */
XUH_Status XUH_Bt_ReadEvent(XUH_Bt *bt, uint8_t *event, unsigned size, unsigned *length,
                            unsigned timeoutTicks);

/* Send an HCI command and wait for its Command Complete event, or for a
 * Command Status event for the same opcode. The return parameters of
 * Command Complete (status first), or the status of Command Status, are
 * stored in `ret`, which holds `retSize` bytes, and their length in
 * `*retLength`. Other events received while waiting are dropped and counted
 * in eventsDropped. Waits up to XUH_BT_COMMAND_TIMEOUT_TICKS. */
XUH_Status XUH_Bt_Command(XUH_Bt *bt, unsigned opcode, const uint8_t *params, unsigned length,
                          uint8_t *ret, unsigned retSize, unsigned *retLength);

/* Send one HCI ACL data packet: 4-byte header and data. */
XUH_Status XUH_Bt_SendAcl(XUH_Bt *bt, const uint8_t *packet, unsigned length);

/* Receive one HCI ACL data packet, as XUH_Bt_ReadEvent() receives an event. */
XUH_Status XUH_Bt_ReadAcl(XUH_Bt *bt, uint8_t *packet, unsigned size, unsigned *length,
                          unsigned timeoutTicks);

/* Receive whichever HCI packet arrives first, an event or ACL data, into
 * `packet`, which holds `size` bytes, and store its type
 * (XUH_BT_PACKET_EVENT or XUH_BT_PACKET_ACL) in `*type` and its length in
 * `*length`. A longer packet is truncated. Both IN endpoints are kept armed,
 * so one direction never waits on the other. Waits up to `timeoutTicks`
 * reference clock ticks, or forever for XUH_BT_WAIT_FOREVER; parts of
 * packets already received are kept across a timeout. This is the receive
 * side of a transport for a Bluetooth host stack. */
XUH_Status XUH_Bt_Receive(XUH_Bt *bt, uint8_t *type, uint8_t *packet, unsigned size,
                          unsigned *length, unsigned timeoutTicks);

#endif /* __XC__ */
#endif
