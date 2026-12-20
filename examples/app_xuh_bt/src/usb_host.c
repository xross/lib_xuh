/* USB Bluetooth example: enumerate a USB Bluetooth controller, load the
 * Realtek firmware patch if one was supplied, then reset the controller,
 * print its address and list the Bluetooth LE devices advertising nearby. */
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
        XUH_Status status = XUH_Bt_ReadEvent(bt, event, sizeof(event), &length, (unsigned)remaining);
        if (status == XUH_ERR_TIMEOUT) break;
        if (status != XUH_OK) {
            printf("Event read failed, status %d\n", status);
            break;
        }
        if (event[0] != XUH_BT_EVT_LE_META || length < 4 || event[2] != LE_ADVERTISING_REPORT)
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
