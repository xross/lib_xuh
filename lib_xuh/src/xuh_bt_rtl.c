/* Realtek RTL8761B firmware patch loading. The protocol (vendor commands,
 * firmware file layout and download sequence) follows the description of
 * the Linux btrtl driver; this is an independent implementation. */
#include <string.h>
#include <xcore/hwtimer.h>

#define DEBUG_UNIT XUH_BT
#include "debug_print.h"

#include "xuh_bt_rtl.h"

enum {
    OP_DOWNLOAD = 0xfc20,      /* Index byte, then up to FRAGMENT_BYTES of patch */
    OP_READ_REG16 = 0xfc61,
    OP_DROP_PATCH = 0xfc66,    /* No completion event */
    OP_READ_ROM_VERSION = 0xfc6d,

    /* An unpatched RTL8761B with a USB interface */
    LMP_SUBVERSION_8761 = 0x8761,
    HCI_REVISION_8761B = 0x000b,
    HCI_VERSION_8761B = 0x0a,
    PROJECT_ID_8761B = 14,

    FRAGMENT_BYTES = 252,
    INDEX_WRAP = 0x7f,         /* After this index, counting restarts at 1 */
    INDEX_LAST = 0x80,         /* Set in the index of the last fragment */

    /* "Realtech" file: signature, version, patch count, then per patch a
     * chip ID, a length (both 16 bits) and an offset (32 bits), in three
     * arrays. The file ends with instructions read backwards from a
     * 4-byte extension signature. */
    FILE_HEADER_BYTES = 14,
    FILE_VERSION_OFFSET = 8,
    FILE_PATCH_COUNT_OFFSET = 12,
    EXTENSION_SIGNATURE_BYTES = 4,
    INSTRUCTION_EOF = 0xff,
    INSTRUCTION_PROJECT_ID = 0x00,

    DROP_SETTLE_TICKS = 20000000,   /* 200 ms */
    DRAIN_TICKS = 5000000           /* 50 ms without an event */
};

static const uint8_t file_signature[8] = {'R', 'e', 'a', 'l', 't', 'e', 'c', 'h'};
static const uint8_t extension_signature[EXTENSION_SIGNATURE_BYTES] = {0x51, 0x04, 0xfd, 0x77};
/* Vendor register holding the security key ID */
static const uint8_t reg_security_project[5] = {0x10, 0xa4, 0xad, 0x00, 0xb0};

static unsigned le16(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wait_ticks(unsigned ticks)
{
    hwtimer_t timer = hwtimer_alloc();
    hwtimer_delay(timer, ticks);
    hwtimer_free(timer);
}

typedef struct {
    uint8_t hciVersion, lmpVersion;
    uint16_t hciRevision, lmpSubversion;
} version_t;

static XUH_Status read_local_version(XUH_Bt *bt, version_t *version)
{
    uint8_t ret[16];
    unsigned length;
    XUH_Status status = XUH_Bt_Command(bt, XUH_BT_OP_READ_LOCAL_VERSION, NULL, 0, ret,
                                       sizeof(ret), &length);
    if (status != XUH_OK) return status;
    /* Status, HCI version, HCI revision, LMP version, manufacturer, LMP subversion */
    if (length != 9 || ret[0]) return XUH_ERR_PROTOCOL;
    version->hciVersion = ret[1];
    version->hciRevision = (uint16_t)le16(ret + 2);
    version->lmpVersion = ret[4];
    version->lmpSubversion = (uint16_t)le16(ret + 7);
    return XUH_OK;
}

static int is_unpatched_8761b(const version_t *v)
{
    return v->lmpSubversion == LMP_SUBVERSION_8761 && v->hciRevision == HCI_REVISION_8761B &&
           v->hciVersion == HCI_VERSION_8761B;
}

/* Discard events until none arrives for DRAIN_TICKS */
static void drain_events(XUH_Bt *bt)
{
    uint8_t event[XUH_BT_EVENT_MAX];
    unsigned length;
    while (XUH_Bt_ReadEvent(bt, event, sizeof(event), &length, DRAIN_TICKS) == XUH_OK) {
    }
}

/* The patch to upload: the selected patch, with its last four bytes replaced
 * by the file's version, then the configuration. Uploaded straight from the
 * caller's arrays, without a copy. */
typedef struct {
    const uint8_t *patch;
    unsigned patchBytes;       /* Including the four version bytes */
    uint8_t version[4];
    const uint8_t *config;
    unsigned configBytes;
} image_t;

static void image_copy(const image_t *image, unsigned offset, uint8_t *dst, unsigned count)
{
    unsigned codeBytes = image->patchBytes - 4;
    while (count) {
        if (offset < codeBytes) {
            *dst = image->patch[offset];
        } else if (offset < image->patchBytes) {
            *dst = image->version[offset - codeBytes];
        } else {
            *dst = image->config[offset - image->patchBytes];
        }
        dst++;
        offset++;
        count--;
    }
}

/* Find the patch for `romVersion` in a "Realtech" firmware file */
static XUH_Status parse_firmware(const uint8_t *fw, unsigned fwLength, unsigned romVersion,
                                 image_t *image, uint32_t *fileVersion)
{
    const unsigned minimum = FILE_HEADER_BYTES + EXTENSION_SIGNATURE_BYTES + 3;
    int projectId = -1;

    if (fwLength < minimum) return XUH_ERR_PROTOCOL;
    if (memcmp(fw, file_signature, sizeof(file_signature))) {
        debug_printf("XUH_BT: not a version 1 Realtek firmware file\n");
        return XUH_ERR_UNSUPPORTED;
    }
    if (memcmp(fw + fwLength - EXTENSION_SIGNATURE_BYTES, extension_signature,
               EXTENSION_SIGNATURE_BYTES)) {
        debug_printf("XUH_BT: firmware extension signature missing\n");
        return XUH_ERR_PROTOCOL;
    }

    /* Read instructions backwards from the extension signature until the
     * project ID: each is data, then a length, then an opcode. */
    unsigned pos = fwLength - EXTENSION_SIGNATURE_BYTES;
    while (pos >= FILE_HEADER_BYTES + 3) {
        unsigned opcode = fw[--pos];
        unsigned length = fw[--pos];
        unsigned data = fw[--pos];
        if (opcode == INSTRUCTION_EOF) break;
        if (length == 0) return XUH_ERR_PROTOCOL;
        if (opcode == INSTRUCTION_PROJECT_ID && length == 1) {
            projectId = (int)data;
            break;
        }
        if (length > pos) break;
        pos -= length;
    }
    if (projectId != PROJECT_ID_8761B) {
        debug_printf("XUH_BT: firmware is for project %d, not the RTL8761B\n", projectId);
        return XUH_ERR_UNSUPPORTED;
    }

    unsigned count = le16(fw + FILE_PATCH_COUNT_OFFSET);
    *fileVersion = le32(fw + FILE_VERSION_OFFSET);
    if (fwLength < minimum + 8 * count) return XUH_ERR_PROTOCOL;

    const uint8_t *chipIds = fw + FILE_HEADER_BYTES;
    const uint8_t *lengths = chipIds + 2 * count;
    const uint8_t *offsets = lengths + 2 * count;
    for (unsigned i = 0; i < count; i++) {
        if (le16(chipIds + 2 * i) != romVersion + 1) continue;
        unsigned length = le16(lengths + 2 * i);
        uint32_t offset = le32(offsets + 4 * i);
        if (offset == 0 || length < 4 || offset > fwLength || length > fwLength - offset)
            return XUH_ERR_PROTOCOL;
        image->patch = fw + offset;
        image->patchBytes = length;
        image->version[0] = fw[FILE_VERSION_OFFSET];
        image->version[1] = fw[FILE_VERSION_OFFSET + 1];
        image->version[2] = fw[FILE_VERSION_OFFSET + 2];
        image->version[3] = fw[FILE_VERSION_OFFSET + 3];
        return XUH_OK;
    }
    debug_printf("XUH_BT: no patch for ROM version %u\n", romVersion);
    return XUH_ERR_UNSUPPORTED;
}

static XUH_Status download(XUH_Bt *bt, const image_t *image, unsigned *fragmentsSent)
{
    uint8_t params[1 + FRAGMENT_BYTES];
    uint8_t ret[8];
    unsigned retLength;
    unsigned total = image->patchBytes + image->configBytes;
    /* As the vendor driver does: one more fragment than whole fragments, so
     * the last may be empty. */
    unsigned fragments = total / FRAGMENT_BYTES + 1;
    unsigned next = 0;

    for (unsigned i = 0; i < fragments; i++) {
        unsigned length = FRAGMENT_BYTES;
        unsigned index = next++;
        if (index == INDEX_WRAP) next = 1;
        if (i == fragments - 1) {
            index |= INDEX_LAST;
            length = total % FRAGMENT_BYTES;
        }
        params[0] = (uint8_t)index;
        image_copy(image, i * FRAGMENT_BYTES, params + 1, length);
        XUH_Status status = XUH_Bt_Command(bt, OP_DOWNLOAD, params, 1 + length, ret,
                                           sizeof(ret), &retLength);
        if (status != XUH_OK) return status;
        /* Status and index */
        if (retLength != 2 || ret[0]) {
            debug_printf("XUH_BT: fragment %u rejected: length %u status 0x%x\n", i, retLength,
                         retLength ? ret[0] : 0);
            return XUH_ERR_PROTOCOL;
        }
        *fragmentsSent = i + 1;
    }
    return XUH_OK;
}

XUH_Status XUH_BtRtl_Setup(XUH_Bt *bt, const uint8_t *firmware, unsigned firmwareLength,
                           const uint8_t *config, unsigned configLength, XUH_BtRtl_Info *info)
{
    XUH_BtRtl_Info local;
    version_t version;
    image_t image;
    uint8_t ret[8];
    unsigned retLength;
    XUH_Status status;

    if (!info) info = &local;
    memset(info, 0, sizeof(*info));
    if (!firmware) return XUH_ERR_PROTOCOL;

    /* A controller left running an earlier patch reports another version:
     * tell it to drop the patch, once, and look again. */
    status = read_local_version(bt, &version);
    if (status == XUH_OK && !is_unpatched_8761b(&version)) {
        debug_printf("XUH_BT: subversion 0x%x revision 0x%x: dropping patch\n",
                     version.lmpSubversion, version.hciRevision);
        status = XUH_Bt_SendCommand(bt, OP_DROP_PATCH, NULL, 0);
        if (status != XUH_OK) return status;
        wait_ticks(DROP_SETTLE_TICKS);
        drain_events(bt);
        info->droppedPatch = 1;
        status = read_local_version(bt, &version);
    }
    if (status != XUH_OK) return status;
    info->hciVersion = version.hciVersion;
    info->hciRevision = version.hciRevision;
    info->lmpVersion = version.lmpVersion;
    info->lmpSubversion = version.lmpSubversion;
    if (!is_unpatched_8761b(&version)) {
        debug_printf("XUH_BT: not an RTL8761B: subversion 0x%x revision 0x%x version 0x%x\n",
                     version.lmpSubversion, version.hciRevision, version.hciVersion);
        return XUH_ERR_UNSUPPORTED;
    }

    status = XUH_Bt_Command(bt, OP_READ_ROM_VERSION, NULL, 0, ret, sizeof(ret), &retLength);
    if (status != XUH_OK) return status;
    if (retLength != 2 || ret[0]) return XUH_ERR_PROTOCOL;
    info->romVersion = ret[1];

    status = XUH_Bt_Command(bt, OP_READ_REG16, reg_security_project,
                            sizeof(reg_security_project), ret, sizeof(ret), &retLength);
    if (status != XUH_OK) return status;
    if (retLength != 3 || ret[0]) return XUH_ERR_PROTOCOL;
    info->keyId = ret[1];

    status = parse_firmware(firmware, firmwareLength, info->romVersion, &image,
                            &info->firmwareVersion);
    if (status != XUH_OK) return status;
    /* The configuration applies only to controllers without a security key */
    image.config = config;
    image.configBytes = config && !info->keyId ? configLength : 0;
    info->configLoaded = image.configBytes != 0;
    info->patchBytes = image.patchBytes + image.configBytes;
    debug_printf("XUH_BT: ROM version %u key %u: uploading %u bytes\n", info->romVersion,
                 info->keyId, info->patchBytes);

    status = download(bt, &image, &info->fragments);
    if (status != XUH_OK) return status;

    status = read_local_version(bt, &version);
    if (status != XUH_OK) return status;
    info->patchedHciRevision = version.hciRevision;
    info->patchedLmpSubversion = version.lmpSubversion;
    return XUH_OK;
}
