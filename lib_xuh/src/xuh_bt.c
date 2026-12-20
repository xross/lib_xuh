#include <string.h>
#include <xcore/hwtimer.h>

#define DEBUG_UNIT XUH_BT
#include "debug_print.h"

#include "xuh_bt.h"

#define XUH_WORD_ALIGNED __attribute__((aligned(4)))

enum {
    REQTYPE_CLASS_DEVICE_OUT = 0x20, /* HCI command on the control endpoint */
    REQ_HCI_COMMAND = 0x00,

    COMMAND_HEADER_BYTES = 3,
    EVENT_HEADER_BYTES = 2,
    ACL_HEADER_BYTES = 4,

    /* Largest packet the driver's packet buffers hold: the full-speed limit */
    PACKET_MAX = 64
};

/* One of the two IN streams, events or ACL data */
typedef struct {
    XUH_Ep ep;
    uint8_t *armed;
    uint8_t *packet;
    unsigned packetSize;
    uint8_t *assembly;
    uint16_t *assembled;
    unsigned capacity;
    unsigned headerBytes;
    int acl;
} stream_t;

static stream_t event_stream(XUH_Bt *bt)
{
    stream_t s = {bt->eventIn, &bt->eventArmed, bt->eventPacket, bt->eventPacketSize,
                  bt->event, &bt->eventLength, sizeof(bt->event), EVENT_HEADER_BYTES, 0};
    return s;
}

static stream_t acl_stream(XUH_Bt *bt)
{
    stream_t s = {bt->aclIn, &bt->aclArmed, bt->aclPacket, bt->aclPacketSize,
                  bt->acl, &bt->aclLength, sizeof(bt->acl), ACL_HEADER_BYTES, 1};
    return s;
}

/* Length of a whole HCI packet from its header */
static unsigned packet_total(const stream_t *s)
{
    const uint8_t *h = s->assembly;
    if (s->acl) return ACL_HEADER_BYTES + ((unsigned)h[2] | ((unsigned)h[3] << 8));
    return EVENT_HEADER_BYTES + h[1];
}

static void arm(stream_t *s)
{
    if (!*s->armed) {
        XUH_InTransfer_Start(s->ep, s->packet);
        *s->armed = 1;
    }
}

/* Add the USB packet that a completed IN transfer, with result `result`,
 * received on stream `s` to the HCI packet being reassembled. When that is
 * complete, copy it (truncated to `size`) to `out`, store its length in
 * `*length` and set `*done`. */
static XUH_Status accept(stream_t *s, int result, uint8_t *out, unsigned size,
                         unsigned *length, int *done)
{
    *s->armed = 0;
    *done = 0;
    if (result < 0) {
        *s->assembled = 0;
        debug_printf("XUH_BT: %s IN failed (%d)\n", s->acl ? "ACL" : "event", result);
        return XUH_Host_TransferStatus(result);
    }
    unsigned count = (unsigned)result;
    /* A transfer that is a whole number of packets ends with a zero-length
     * packet, after the HCI packet is complete: skip it. */
    if (count == 0 && *s->assembled == 0) return XUH_OK;
    if (count > s->packetSize || count > s->capacity - *s->assembled) {
        *s->assembled = 0;
        debug_printf("XUH_BT: %s packet overflow\n", s->acl ? "ACL" : "event");
        return XUH_ERR_PROTOCOL;
    }
    memcpy(s->assembly + *s->assembled, s->packet, count);
    *s->assembled = (uint16_t)(*s->assembled + count);

    if (*s->assembled >= s->headerBytes) {
        unsigned total = packet_total(s);
        if (total > s->capacity) {
            *s->assembled = 0;
            return XUH_ERR_NO_RESOURCE;
        }
        if (*s->assembled >= total) {
            /* A USB transfer carries one HCI packet */
            XUH_Status status = *s->assembled == total ? XUH_OK : XUH_ERR_PROTOCOL;
            unsigned copy = total < size ? total : size;
            memcpy(out, s->assembly, copy);
            *length = copy;
            *s->assembled = 0;
            *done = 1;
            return status;
        }
    }
    if (count < s->packetSize) {
        /* A short packet ends the transfer before the HCI packet did */
        debug_printf("XUH_BT: %s packet truncated after %d bytes\n", s->acl ? "ACL" : "event",
                     *s->assembled);
        *s->assembled = 0;
        return XUH_ERR_PROTOCOL;
    }
    return XUH_OK;
}

/* Reference clock ticks remaining until `deadline`, or 0 if it has passed */
static unsigned remaining_ticks(uint32_t deadline)
{
    int32_t remaining = (int32_t)(deadline - get_reference_time());
    return remaining > 0 ? (unsigned)remaining : 0;
}

/* Longest single wait while waiting forever: well inside the timer's range */
#define WAIT_FOREVER_SLICE_TICKS 100000000u /* 1 s */

static XUH_Status read_packet(stream_t *s, uint8_t *out, unsigned size, unsigned *length,
                              unsigned timeoutTicks)
{
    uint32_t deadline = get_reference_time() + timeoutTicks;

    *length = 0;
    while (1) {
        int result, done;
        XUH_Status status;

        arm(s);
        if (timeoutTicks == XUH_BT_WAIT_FOREVER) {
            result = XUH_InTransfer_Complete(s->ep);
        } else {
            unsigned ticks = remaining_ticks(deadline);
            if (!ticks || !XUH_InTransfer_WaitFor(s->ep, ticks, &result))
                return XUH_ERR_TIMEOUT; /* Still armed, partial packet kept */
        }
        status = accept(s, result, out, size, length, &done);
        if (status != XUH_OK || done) return status;
    }
}

XUH_Status XUH_Bt_Open(XUH_Bt *bt, XUH_Host *host, const XUH_Device *device)
{
    const XUH_EndpointInfo *eventIn = NULL, *aclIn = NULL, *aclOut = NULL;
    const XUH_InterfaceInfo *interface = NULL;
    XUH_Status status;

    memset(bt, 0, sizeof(*bt));
    /* Interface 0, alternate 0, carries commands, events and ACL data. The
     * isochronous interface (SCO) is not used. */
    for (unsigned i = 0; i < device->interfaceCount; i++) {
        const XUH_InterfaceInfo *candidate = &device->interfaces[i];
        if (candidate->classCode == XUH_BT_CLASS && candidate->subClass == XUH_BT_SUBCLASS_RF &&
            candidate->protocol == XUH_BT_PROTOCOL_BLUETOOTH && candidate->alternate == 0) {
            interface = candidate;
            break;
        }
    }
    if (!interface) return XUH_ERR_UNSUPPORTED;

    for (unsigned i = 0; i < interface->endpointCount; i++) {
        const XUH_EndpointInfo *endpoint = &interface->endpoints[i];
        unsigned type = endpoint->attributes & XUH_EP_TYPE_MASK;
        int in = (endpoint->address & XUH_DIR_IN) != 0;
        if (type == XUH_EP_TYPE_INTERRUPT && in && !eventIn) eventIn = endpoint;
        else if (type == XUH_EP_TYPE_BULK && in && !aclIn) aclIn = endpoint;
        else if (type == XUH_EP_TYPE_BULK && !in && !aclOut) aclOut = endpoint;
    }
    if (!eventIn || !aclIn || !aclOut) return XUH_ERR_UNSUPPORTED;
    /* The packet buffers are sized for full-speed packets */
    if (!eventIn->maxPacketSize || eventIn->maxPacketSize > PACKET_MAX ||
        !aclIn->maxPacketSize || aclIn->maxPacketSize > PACKET_MAX ||
        !aclOut->maxPacketSize || aclOut->maxPacketSize > PACKET_MAX)
        return XUH_ERR_UNSUPPORTED;

    bt->host = host;
    bt->interfaceNumber = interface->number;
    bt->eventPacketSize = eventIn->maxPacketSize;
    bt->aclPacketSize = aclIn->maxPacketSize;
    status = XUH_Host_ClaimEndpoint(host, eventIn->address, &bt->eventIn);
    if (status == XUH_OK) status = XUH_Host_ClaimEndpoint(host, aclIn->address, &bt->aclIn);
    if (status == XUH_OK) status = XUH_Host_ClaimEndpoint(host, aclOut->address, &bt->aclOut);
    debug_printf("XUH_BT: open interface %u: event 0x%x, ACL in 0x%x out 0x%x, status %d\n",
                 interface->number, eventIn->address, aclIn->address, aclOut->address, status);
    return status;
}

XUH_Status XUH_Bt_SendCommand(XUH_Bt *bt, unsigned opcode, const uint8_t *params,
                              unsigned length)
{
    uint8_t command[COMMAND_HEADER_BYTES + XUH_BT_COMMAND_PARAMS_MAX];

    if (length > XUH_BT_COMMAND_PARAMS_MAX || (length && !params)) return XUH_ERR_PROTOCOL;
    command[0] = (uint8_t)opcode;
    command[1] = (uint8_t)(opcode >> 8);
    command[2] = (uint8_t)length;
    if (length) memcpy(command + COMMAND_HEADER_BYTES, params, length);
    return XUH_Host_ControlOut(bt->host, REQTYPE_CLASS_DEVICE_OUT, REQ_HCI_COMMAND, 0, 0,
                               command, COMMAND_HEADER_BYTES + length);
}

XUH_Status XUH_Bt_ReadEvent(XUH_Bt *bt, uint8_t *event, unsigned size, unsigned *length,
                            unsigned timeoutTicks)
{
    stream_t s = event_stream(bt);
    return read_packet(&s, event, size, length, timeoutTicks);
}

XUH_Status XUH_Bt_ReadAcl(XUH_Bt *bt, uint8_t *packet, unsigned size, unsigned *length,
                          unsigned timeoutTicks)
{
    stream_t s = acl_stream(bt);
    return read_packet(&s, packet, size, length, timeoutTicks);
}

XUH_Status XUH_Bt_Receive(XUH_Bt *bt, uint8_t *type, uint8_t *packet, unsigned size,
                          unsigned *length, unsigned timeoutTicks)
{
    stream_t streams[2] = {event_stream(bt), acl_stream(bt)};
    const uint8_t types[2] = {XUH_BT_PACKET_EVENT, XUH_BT_PACKET_ACL};
    uint32_t deadline = get_reference_time() + timeoutTicks;

    *length = 0;
    while (1) {
        unsigned which, ticks;
        int result, done;
        XUH_Status status;

        /* Both endpoints stay armed, so neither direction waits for the other */
        arm(&streams[0]);
        arm(&streams[1]);
        if (timeoutTicks == XUH_BT_WAIT_FOREVER) {
            ticks = WAIT_FOREVER_SLICE_TICKS;
        } else {
            ticks = remaining_ticks(deadline);
            if (!ticks) return XUH_ERR_TIMEOUT;
        }
        if (!XUH_InTransfer_WaitForEither(bt->eventIn, bt->aclIn, ticks, &which, &result))
            continue; /* Checked against the deadline above */
        status = accept(&streams[which], result, packet, size, length, &done);
        if (done || status != XUH_OK) {
            *type = types[which];
            return status;
        }
    }
}

XUH_Status XUH_Bt_Command(XUH_Bt *bt, unsigned opcode, const uint8_t *params, unsigned length,
                          uint8_t *ret, unsigned retSize, unsigned *retLength)
{
    uint8_t event[XUH_BT_EVENT_MAX];
    uint32_t deadline;
    XUH_Status status;

    *retLength = 0;
    status = XUH_Bt_SendCommand(bt, opcode, params, length);
    if (status != XUH_OK) {
        debug_printf("XUH_BT: command 0x%x not sent (%d)\n", opcode, status);
        return status;
    }

    deadline = get_reference_time() + XUH_BT_COMMAND_TIMEOUT_TICKS;
    while (1) {
        unsigned eventLength;
        int32_t remaining = (int32_t)(deadline - get_reference_time());
        if (remaining <= 0) status = XUH_ERR_TIMEOUT;
        else status = XUH_Bt_ReadEvent(bt, event, sizeof(event), &eventLength, (unsigned)remaining);
        if (status != XUH_OK) {
            debug_printf("XUH_BT: command 0x%x: no completion (%d)\n", opcode, status);
            return status;
        }

        /* Command Complete: count, opcode, return parameters */
        if (event[0] == XUH_BT_EVT_COMMAND_COMPLETE && eventLength >= 5 &&
            ((unsigned)event[3] | ((unsigned)event[4] << 8)) == opcode) {
            unsigned count = eventLength - 5;
            if (count > retSize) count = retSize;
            memcpy(ret, event + 5, count);
            *retLength = count;
            return XUH_OK;
        }
        /* Command Status: status, count, opcode */
        if (event[0] == XUH_BT_EVT_COMMAND_STATUS && eventLength >= 6 &&
            ((unsigned)event[4] | ((unsigned)event[5] << 8)) == opcode) {
            if (retSize) {
                ret[0] = event[2];
                *retLength = 1;
            }
            return XUH_OK;
        }
        bt->eventsDropped++;
    }
}

XUH_Status XUH_Bt_SendAcl(XUH_Bt *bt, const uint8_t *packet, unsigned length)
{
    uint8_t chunk[PACKET_MAX] XUH_WORD_ALIGNED;
    unsigned sent = 0;

    if (length < ACL_HEADER_BYTES ||
        length != ACL_HEADER_BYTES + ((unsigned)packet[2] | ((unsigned)packet[3] << 8)))
        return XUH_ERR_PROTOCOL;
    while (sent < length) {
        unsigned count = length - sent < bt->aclPacketSize ? length - sent : bt->aclPacketSize;
        memcpy(chunk, packet + sent, count);
        int result = XUH_OutTransfer(bt->aclOut, chunk, count);
        if (result < 0) return XUH_Host_TransferStatus(result);
        sent += count;
    }
    return XUH_OK;
}
