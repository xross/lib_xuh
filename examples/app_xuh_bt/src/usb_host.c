/* USB Bluetooth example: enumerate a USB Bluetooth controller, load the
 * Realtek firmware patch if one was supplied, then reset the controller,
 * print its address, check ACL data in the controller's local loopback mode
 * and list the Bluetooth LE devices advertising nearby. */
#include <stdio.h>
#include <string.h>
#include <xcore/hwtimer.h>

#include "xuh_host.h"
#include "xuh_bt.h"
#include "xuh_bt_rtl.h"
#include "usb_host.h"

/* The firmware files embedded by bt_firmware.S; sizes are 0 if not given */
extern const uint8_t bt_firmware[];
extern const unsigned bt_firmware_size;
extern const uint8_t bt_config[];
extern const unsigned bt_config_size;

#define SCAN_SECONDS      10
#define TICKS_PER_SECOND  100000000
#define MAX_SEEN          32

enum {
    OP_READ_BUFFER_SIZE = 0x1005,
    OP_WRITE_LOOPBACK_MODE = 0x1802,
    EVT_CONNECTION_COMPLETE = 0x03,
    LOOPBACK_LOCAL = 0x01,
    LOOPBACK_OFF = 0x00,
    LOOPBACK_BYTES = 100, /* More than one 64-byte USB packet each way */
    PB_FIRST_FLUSHABLE = 0x2000,
    OP_SET_EVENT_MASK = 0x0c01,
    OP_LE_SET_SCAN_PARAMETERS = 0x200b,
    OP_LE_SET_SCAN_ENABLE = 0x200c,
    LE_ADVERTISING_REPORT = 0x02,
    AD_SHORT_NAME = 0x08,
    AD_COMPLETE_NAME = 0x09
};

typedef struct {
    uint8_t address[6];
    uint8_t named;
} seen_t;

static seen_t seen[MAX_SEEN];
static unsigned seenCount, reports;
static void print_device(const XUH_Device *device)
{
    printf("USB device %04x:%04x, %s speed, %u interface(s)\n", device->vendorId,
           device->productId, device->speed == XUH_SPEED_FULL ? "full" : "high",
           device->interfaceCount);
}

static void print_address(const uint8_t *address)
{
    /* HCI sends the address least significant byte first */
    printf("%02x:%02x:%02x:%02x:%02x:%02x", address[5], address[4], address[3], address[2],
           address[1], address[0]);
}

/* A command whose only return parameter of interest is its status */
static int command(XUH_Bt *bt, const char *name, unsigned opcode, const uint8_t *params,
                   unsigned length, uint8_t *ret, unsigned retSize, unsigned *retLength)
{
    uint8_t local[16];
    unsigned localLength;
    if (!ret) {
        ret = local;
        retSize = sizeof(local);
        retLength = &localLength;
    }
    XUH_Status status = XUH_Bt_Command(bt, opcode, params, length, ret, retSize, retLength);
    if (status != XUH_OK || *retLength < 1 || ret[0] != 0) {
        printf("%s failed: status %d, HCI status 0x%02x\n", name, status,
               *retLength ? ret[0] : 0);
        return -1;
    }
    return 0;
}

/* Find the local name in advertising data, or NULL */
static const uint8_t *find_name(const uint8_t *data, unsigned length, unsigned *nameLength)
{
    unsigned i = 0;
    while (i < length) {
        unsigned fieldLength = data[i];
        if (fieldLength == 0 || fieldLength > length - i - 1) break;
        unsigned type = data[i + 1];
        if (type == AD_SHORT_NAME || type == AD_COMPLETE_NAME) {
            *nameLength = fieldLength - 1;
            return data + i + 2;
        }
        i += fieldLength + 1;
    }
    return NULL;
}

/* One advertising report: event type, address type, address, data length,
 * data, RSSI. Returns its length, or 0 if malformed. */
static unsigned report(const uint8_t *r, unsigned length)
{
    if (length < 10) return 0;
    unsigned dataLength = r[8];
    if (length < 10 + dataLength) return 0;
    const uint8_t *address = r + 2;
    int rssi = (int8_t)r[9 + dataLength];
    unsigned nameLength = 0;
    const uint8_t *name = find_name(r + 9, dataLength, &nameLength);
    unsigned i;

    reports++;
    for (i = 0; i < seenCount; i++)
        if (!memcmp(seen[i].address, address, 6)) break;
    if (i < seenCount && (seen[i].named || !name)) return 10 + dataLength;
    if (i == seenCount) {
        if (seenCount == MAX_SEEN) return 10 + dataLength;
        memcpy(seen[seenCount++].address, address, 6);
    }
    seen[i].named = name != NULL;

    printf("  LE ");
    print_address(address);
    printf(" (%s) RSSI %d dBm", r[1] & 1 ? "random" : "public", rssi);
    if (name) printf(" \"%.*s\"", (int)nameLength, (const char *)name);
    printf("\n");
    return 10 + dataLength;
}

/* Received packets: events and ACL data */
static uint8_t rx[XUH_BT_ACL_MAX];

static unsigned le16(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static unsigned ticks_until(uint32_t deadline)
{
    int32_t remaining = (int32_t)(deadline - get_reference_time());
    return remaining > 0 ? (unsigned)remaining : 0;
}

/* Send Write Loopback Mode and collect, in whatever order they come, its
 * Command Complete event and, entering loopback, the Connection Complete
 * event for the loopback connection. Returns the HCI status, or -1. */
static int set_loopback(XUH_Bt *bt, uint8_t mode, int *handle)
{
    uint32_t deadline = get_reference_time() + TICKS_PER_SECOND;
    int status = -1;

    if (XUH_Bt_SendCommand(bt, OP_WRITE_LOOPBACK_MODE, &mode, 1) != XUH_OK) return -1;
    while (status < 0 || (mode != LOOPBACK_OFF && status == 0 && *handle < 0)) {
        unsigned ticks = ticks_until(deadline), length;
        uint8_t type;
        if (!ticks || XUH_Bt_Receive(bt, &type, rx, sizeof(rx), &length, ticks) != XUH_OK)
            return -1;
        if (type != XUH_BT_PACKET_EVENT) continue;
        if (rx[0] == XUH_BT_EVT_COMMAND_COMPLETE && length >= 6 &&
            le16(rx + 3) == OP_WRITE_LOOPBACK_MODE)
            status = rx[5];
        else if (rx[0] == EVT_CONNECTION_COMPLETE && length >= 5 && rx[2] == 0 && *handle < 0)
            *handle = (int)(le16(rx + 3) & 0x0fff);
    }
    return status;
}

/* Send one ACL packet in the controller's local loopback mode and check that
 * the same data comes back: both directions of the ACL path, without a
 * remote device. */
static void acl_loopback(XUH_Bt *bt)
{
    static uint8_t tx[4 + LOOPBACK_BYTES];
    uint8_t ret[16];
    unsigned retLength, bytes, length;
    int handle = -1, status, echoed = 0;

    if (command(bt, "Read Buffer Size", OP_READ_BUFFER_SIZE, NULL, 0, ret, sizeof(ret),
                &retLength) || retLength < 8)
        return;
    bytes = le16(ret + 1) < LOOPBACK_BYTES ? le16(ret + 1) : LOOPBACK_BYTES;

    status = set_loopback(bt, LOOPBACK_LOCAL, &handle);
    if (status > 0) {
        printf("ACL loopback not supported: HCI status 0x%02x\n", status);
        return;
    }
    if (status < 0 || handle < 0) {
        printf("ACL loopback failed: no %s\n", status < 0 ? "command completion" : "connection");
        return;
    }

    tx[0] = (uint8_t)handle;
    tx[1] = (uint8_t)(((unsigned)handle | PB_FIRST_FLUSHABLE) >> 8);
    tx[2] = (uint8_t)bytes;
    tx[3] = (uint8_t)(bytes >> 8);
    for (unsigned i = 0; i < bytes; i++) tx[4 + i] = (uint8_t)(i * 7 + 3);
    if (XUH_Bt_SendAcl(bt, tx, 4 + bytes) != XUH_OK) {
        printf("ACL loopback failed: send\n");
    } else {
        uint32_t deadline = get_reference_time() + TICKS_PER_SECOND;
        uint8_t type = 0;
        while (!echoed) {
            unsigned ticks = ticks_until(deadline);
            if (!ticks || XUH_Bt_Receive(bt, &type, rx, sizeof(rx), &length, ticks) != XUH_OK)
                break;
            if (type == XUH_BT_PACKET_ACL) echoed = 1;
        }
        if (!echoed)
            printf("ACL loopback failed: nothing came back\n");
        else if (length != 4 + bytes || (int)(le16(rx) & 0x0fff) != handle ||
                 memcmp(rx + 4, tx + 4, bytes))
            printf("ACL loopback failed: %u bytes came back on handle 0x%03x\n", length,
                   le16(rx) & 0x0fff);
        else
            printf("ACL loopback: %u bytes sent and received back on handle 0x%03x\n", bytes,
                   (unsigned)handle);
    }
    if (set_loopback(bt, LOOPBACK_OFF, &handle) != 0)
        printf("ACL loopback failed: could not leave loopback mode\n");
}

static void scan(XUH_Bt *bt)
{
    /* The default event mask, and the LE Meta event */
    static const uint8_t eventMask[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0x1f, 0x00, 0x20};
    /* Active scan, 60 ms interval, 30 ms window, public address, no filter */
    static const uint8_t scanParameters[7] = {0x01, 0x60, 0x00, 0x30, 0x00, 0x00, 0x00};
    static const uint8_t scanOn[2] = {0x01, 0x01};  /* Enable, filter duplicates */
    static const uint8_t scanOff[2] = {0x00, 0x00};
    uint8_t event[XUH_BT_EVENT_MAX];

    if (command(bt, "Set Event Mask", OP_SET_EVENT_MASK, eventMask, sizeof(eventMask), NULL, 0, NULL) ||
        command(bt, "LE Set Scan Parameters", OP_LE_SET_SCAN_PARAMETERS, scanParameters,
                sizeof(scanParameters), NULL, 0, NULL) ||
        command(bt, "LE Set Scan Enable", OP_LE_SET_SCAN_ENABLE, scanOn, sizeof(scanOn), NULL, 0, NULL))
        return;

    printf("LE scan for %u s:\n", SCAN_SECONDS);
    uint32_t end = get_reference_time() + SCAN_SECONDS * TICKS_PER_SECOND;
    while (1) {
        int32_t remaining = (int32_t)(end - get_reference_time());
        unsigned length;
        if (remaining <= 0) break;
        uint8_t type;
        XUH_Status status = XUH_Bt_Receive(bt, &type, event, sizeof(event), &length,
                                           (unsigned)remaining);
        if (status == XUH_ERR_TIMEOUT) break;
        if (status != XUH_OK) {
            printf("Receive failed, status %d\n", status);
            break;
        }
        if (type != XUH_BT_PACKET_EVENT || event[0] != XUH_BT_EVT_LE_META || length < 4 || event[2] != LE_ADVERTISING_REPORT)
            continue;
        /* Reports one after another, as controllers send them */
        unsigned offset = 4;
        for (unsigned n = event[3]; n && offset < length; n--) {
            unsigned used = report(event + offset, length - offset);
            if (!used) break;
            offset += used;
        }
    }
    command(bt, "LE Set Scan Enable", OP_LE_SET_SCAN_ENABLE, scanOff, sizeof(scanOff), NULL, 0, NULL);
    printf("LE scan: %u device(s), %u report(s)\n", seenCount, reports);
}

static void use_controller(XUH_Bt *bt)
{
    uint8_t ret[16];
    unsigned retLength;

    if (bt_firmware_size) {
        XUH_BtRtl_Info info;
        XUH_Status status = XUH_BtRtl_Setup(bt, bt_firmware, bt_firmware_size,
                                            bt_config_size ? bt_config : NULL, bt_config_size,
                                            &info);
        if (status == XUH_OK) {
            printf("Realtek RTL8761B: ROM version %u, %s%u bytes of firmware 0x%08x loaded in %u "
                   "commands\n", info.romVersion, info.droppedPatch ? "earlier patch dropped, " : "",
                   info.patchBytes, (unsigned)info.firmwareVersion, info.fragments);
        } else if (status == XUH_ERR_UNSUPPORTED) {
            printf("Not an RTL8761B controller (or not this firmware): using its own firmware\n");
        } else {
            printf("Firmware load failed, status %d\n", status);
            return;
        }
    } else {
        printf("No firmware supplied: using the controller's ROM firmware\n");
    }

    if (command(bt, "Reset", XUH_BT_OP_RESET, NULL, 0, NULL, 0, NULL)) return;
    if (command(bt, "Read Local Version", XUH_BT_OP_READ_LOCAL_VERSION, NULL, 0, ret,
                sizeof(ret), &retLength) == 0 && retLength == 9)
        printf("HCI version 0x%02x revision 0x%04x, LMP version 0x%02x subversion 0x%04x, "
               "manufacturer 0x%04x\n", ret[1], ret[2] | (ret[3] << 8), ret[4],
               ret[7] | (ret[8] << 8), ret[5] | (ret[6] << 8));
    if (command(bt, "Read BD_ADDR", XUH_BT_OP_READ_BD_ADDR, NULL, 0, ret, sizeof(ret),
                &retLength) == 0 && retLength == 7) {
        printf("BD_ADDR ");
        print_address(ret + 1);
        printf("\n");
    }
    acl_loopback(bt);
    scan(bt);
}

void UsbHost(chanend c_out[], unsigned n_out, chanend c_in[], unsigned n_in)
{
    static XUH_Host host;
    static XUH_Device device;
    static XUH_Bt bt;
    XUH_Status status;

    /* Slot 0 in each direction is the control endpoint; the rest are for
     * class drivers. */
    XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], n_out - 1, &c_in[1], n_in - 1);

    printf("Waiting for a USB device\n");
    status = XUH_Host_WaitForDevice(&host, &device);
    if (status != XUH_OK) {
        printf("Enumeration failed, status %d\n", status);
    } else {
        print_device(&device);
        status = XUH_Bt_Open(&bt, &host, &device);
        if (status == XUH_OK)
            use_controller(&bt);
        else if (status == XUH_ERR_UNSUPPORTED)
            printf("Not a Bluetooth controller\n");
        else
            printf("Bluetooth open failed, status %d\n", status);
    }
    printf("Done\n");

    while (1);
}
