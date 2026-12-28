#include "xuh_config.h"

#if XUH_MSC_FATFS

#include <stddef.h>

#include "ff.h"
#include "diskio.h"
#include "xuh_msc.h"

/* The open device of each FatFs physical drive, or NULL. XUH_Msc_Open()
 * changes this through the two functions below. */
static XUH_Msc *drives[FF_VOLUMES];

static XUH_Msc *device_of(BYTE drive)
{
    return drive < FF_VOLUMES ? drives[drive] : NULL;
}

int xuh_msc_fatfs_release(XUH_Msc *msc)
{
    int released = -1;
    for (int drive = 0; drive < FF_VOLUMES; drive++) {
        if (drives[drive] == msc) {
            drives[drive] = NULL;
            released = drive;
        }
    }
    return released;
}

/* The drive that the device had, if any. Otherwise the first free drive, or
 * the last drive when every drive has a device: with FatFs configured for
 * one volume, drive 0 is then the device most recently opened. */
void xuh_msc_fatfs_assign(XUH_Msc *msc, int drive)
{
    if (drive < 0) {
        drive = 0;
        while (drive < FF_VOLUMES - 1 && drives[drive]) drive++;
    }
    drives[drive] = msc;
    msc->drive = (uint8_t)drive;
}

DSTATUS disk_status(BYTE drive)
{
    return device_of(drive) ? 0 : STA_NOINIT;
}

/* XUH_Msc_Open() has already brought the unit up. */
DSTATUS disk_initialize(BYTE drive)
{
    return disk_status(drive);
}

DRESULT disk_read(BYTE drive, BYTE *buffer, LBA_t sector, UINT count)
{
    XUH_Msc *msc = device_of(drive);

    if (drive >= FF_VOLUMES || count == 0) return RES_PARERR;
    if (!msc) return RES_NOTRDY;
    return XUH_Msc_Read(msc, (uint32_t)sector, count, buffer) == XUH_OK ? RES_OK : RES_ERROR;
}

/* There is no SCSI WRITE implementation. Never report success. */
DRESULT disk_write(BYTE drive, const BYTE *buffer, LBA_t sector, UINT count)
{
    (void)buffer;
    (void)sector;
    (void)count;
    return drive < FF_VOLUMES ? RES_WRPRT : RES_PARERR;
}

DRESULT disk_ioctl(BYTE drive, BYTE command, void *buffer)
{
    XUH_Msc *msc = device_of(drive);

    if (drive >= FF_VOLUMES) return RES_PARERR;
    if (!msc) return RES_NOTRDY;

    switch (command) {
    case CTRL_SYNC:
        return RES_OK;
    case GET_SECTOR_COUNT:
        *(LBA_t *)buffer = (LBA_t)msc->blockCount;
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buffer = (WORD)msc->blockSize;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buffer = 1;
        return RES_OK;
    default:
        return RES_PARERR;
    }
}

/* Fixed to 1 January 2010. */
DWORD get_fattime(void)
{
    return ((DWORD)(2010 - 1980) << 25) | ((DWORD)1 << 21) | ((DWORD)1 << 16);
}

#endif /* XUH_MSC_FATFS */
