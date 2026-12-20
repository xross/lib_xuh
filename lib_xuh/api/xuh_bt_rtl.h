/* Realtek RTL8761B USB Bluetooth controllers (RTL8761BU, as in the ASUS
 * USB-BT500): firmware patch loading over HCI.
 *
 * The controller holds no firmware patch of its own: it must be loaded after
 * every power-up. XUH_BtRtl_Setup() identifies the controller, selects the
 * patch for its ROM version from a Realtek "Realtech" (version 1) firmware
 * file, appends the configuration file and uploads them with Realtek vendor
 * commands. The firmware files are not part of lib_xuh: the application
 * supplies them (for example rtl8761bu_fw.bin and rtl8761bu_config.bin from
 * the linux-firmware repository), usually embedded in its executable.
 *
 * A controller still running a patch from an earlier run (the board was
 * reset without removing the controller's power) is told to drop it, then
 * patched again.
 *
 * C API, with the same threading rules as xuh_host.h.
 */
#ifndef XUH_BT_RTL_H_
#define XUH_BT_RTL_H_

#include <stdint.h>
#include "xuh_bt.h"

#ifndef __XC__

/* What XUH_BtRtl_Setup() found and did */
typedef struct {
    /* HCI_Read_Local_Version_Information before patching */
    uint8_t hciVersion, lmpVersion;
    uint16_t hciRevision, lmpSubversion;
    uint8_t romVersion;
    uint8_t keyId;
    uint8_t droppedPatch;      /* An earlier patch was running and was dropped */
    uint8_t configLoaded;      /* The configuration file was appended */
    uint32_t firmwareVersion;  /* From the firmware file */
    unsigned patchBytes;       /* Bytes uploaded, configuration included */
    unsigned fragments;        /* Download commands sent */
    /* HCI_Read_Local_Version_Information after patching */
    uint16_t patchedHciRevision, patchedLmpSubversion;
} XUH_BtRtl_Info;

/* Identify the controller opened as `bt`, load the patch for it from
 * `firmware` (and `config`, which may be NULL) and describe the result in
 * `info`, which may be NULL.
 *
 * Returns XUH_ERR_UNSUPPORTED for a controller that is not an RTL8761B, or a
 * firmware file of another format or for another chip; XUH_ERR_PROTOCOL for
 * a malformed firmware file or reply. The controller should be reset (HCI
 * Reset) after a successful load. */
XUH_Status XUH_BtRtl_Setup(XUH_Bt *bt, const uint8_t *firmware, unsigned firmwareLength,
                           const uint8_t *config, unsigned configLength, XUH_BtRtl_Info *info);

#endif /* __XC__ */
#endif
