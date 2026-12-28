/* USB hub example: enumerate a hub and the mass storage devices behind it.
 * Read the start of each device, first one device at a time and then all of
 * them at the same time, each from its own task, and compare the data.
 * Nothing is written to a device. */
#include <stdio.h>
#include <xcore/hwtimer.h>
#include <xcore/parallel.h>

#include "xuh_host.h"
#include "xuh_hub.h"
#include "xuh_msc.h"
#include "usb_host.h"

enum { MAX_DEVICES = 4,
       READ_BLOCKS = 64,                        /* In each command: 32 KiB */
       TEST_BYTES = 4 * 1024 * 1024,            /* Read from each device */
       TICKS_PER_MS = 100000 };                 /* 100 MHz reference clock */

typedef struct {
    XUH_Host host;
    XUH_Device device;
    XUH_Msc msc;
    unsigned port;
    /* Of the last read_device() */
    XUH_Status status;
    unsigned checksum, milliseconds, kibibytes;
    unsigned long long elapsed; /* Ticks from the start to the end of the read */
    /* Whole blocks are received straight into this, so it must be word aligned */
    uint32_t buffer[READ_BLOCKS * XUH_MSC_BLOCK_BYTES / 4];
} Storage;

static Storage storage[MAX_DEVICES];
static unsigned storageCount;
/* Mass storage devices that were opened. Each keeps a channel slot in each
 * direction, also one that is too small to read, and the example has slots
 * for MAX_DEVICES: see xuh_conf.h. */
static unsigned openCount;

/* Read the start of a device, and make a checksum of the data: FNV-1a, of
 * words and not bytes, so that it changes with the order of the data. The
 * reference time wraps every 42.9 seconds: sum the time of each command,
 * and the time of each pass of the loop for the elapsed time. */
static void read_device(Storage *s)
{
    unsigned total = TEST_BYTES / XUH_MSC_BLOCK_BYTES;
    unsigned long long ticks = 0;
    unsigned done = 0;
    unsigned last = get_reference_time();

    if (total > s->msc.blockCount) total = s->msc.blockCount;
    total -= total % READ_BLOCKS;
    s->checksum = 2166136261u;
    s->status = XUH_OK;
    s->elapsed = 0;
    while (done < total) {
        unsigned start = get_reference_time();
        s->status = XUH_Msc_Read(&s->msc, done, READ_BLOCKS, (uint8_t *)s->buffer);
        ticks += get_reference_time() - start;
        if (s->status != XUH_OK) break;
        done += READ_BLOCKS;
        for (unsigned i = 0; i < sizeof(s->buffer) / sizeof(s->buffer[0]); i++)
            s->checksum = (s->checksum ^ s->buffer[i]) * 16777619u;
        unsigned now = get_reference_time();
        s->elapsed += now - last;
        last = now;
    }
    s->milliseconds = (unsigned)(ticks / TICKS_PER_MS);
    s->kibibytes = done * XUH_MSC_BLOCK_BYTES / 1024;
}

static unsigned rate(const Storage *s)
{
    return s->milliseconds ? s->kibibytes * 1000 / s->milliseconds : 0;
}

/* One task for each device. A task with no device returns at once. */
DECLARE_JOB(read_task, (unsigned));

void read_task(unsigned index)
{
    if (index < storageCount) read_device(&storage[index]);
}

static void read_alone_then_together(void)
{
    unsigned alone[MAX_DEVICES];
    unsigned kibibytes = 0, failed = 0;

    printf("Reads of %u KiB, %u bytes at a time, one device at a time:\n",
           TEST_BYTES / 1024, READ_BLOCKS * XUH_MSC_BLOCK_BYTES);
    for (unsigned i = 0; i < storageCount; i++) {
        Storage *s = &storage[i];
        read_device(s);
        alone[i] = s->checksum;
        if (s->status != XUH_OK) {
            printf("  Port %u: read failed, status %d\n", s->port, s->status);
            failed = 1;
        } else {
            printf("  Port %u: %5u ms = %5u KiB/s, checksum 0x%08x\n", s->port, s->milliseconds,
                   rate(s), s->checksum);
        }
    }

    /* The tasks start together: the time for all is that of the longest */
    printf("The same reads from all devices at the same time:\n");
    PAR_JOBS(PJOB(read_task, (0)), PJOB(read_task, (1)), PJOB(read_task, (2)), PJOB(read_task, (3)));
    unsigned long long elapsed = 0;
    for (unsigned i = 0; i < storageCount; i++) {
        Storage *s = &storage[i];
        if (s->elapsed > elapsed) elapsed = s->elapsed;
        if (s->status != XUH_OK) {
            printf("  Port %u: read failed, status %d\n", s->port, s->status);
            failed = 1;
        } else {
            printf("  Port %u: %5u ms = %5u KiB/s, checksum 0x%08x: %s\n", s->port, s->milliseconds,
                   rate(s), s->checksum, s->checksum == alone[i] ? "same data" : "DIFFERENT DATA");
            if (s->checksum != alone[i]) failed = 1;
            kibibytes += s->kibibytes;
        }
    }
    /* A read that failed has no time: the rate would be too high */
    if (!failed)
    {
        unsigned milliseconds = (unsigned)(elapsed / TICKS_PER_MS);
        printf("  Total: %u KiB in %u ms = %u KiB/s\n", kibibytes, milliseconds,
               milliseconds ? kibibytes * 1000 / milliseconds : 0);
    }
    printf(failed ? "FAIL: a device gave an error or different data\n"
                  : "PASS: every device gave the same data both times\n");
}

static void enumerate_ports(XUH_Hub *hub)
{
    /* What the hub and the devices can take from the host port */
    unsigned current = hub->busCurrent;

    for (unsigned port = 1; port <= hub->portCount; port++) {
        if (openCount == MAX_DEVICES)
        {
            printf("Port %u: not used, the example has channel slots for %u devices\n", port,
                   openCount);
            continue;
        }
        Storage *s = &storage[storageCount];
        XUH_Status status = XUH_Hub_EnumeratePort(hub, port, &s->host, &s->device);
        if (status == XUH_ERR_DISCONNECTED) {
            printf("Port %u: no device\n", port);
        } else if (status == XUH_ERR_UNSUPPORTED) {
            printf("Port %u: a low-speed device, which is not supported\n", port);
        } else if (status != XUH_OK) {
            printf("Port %u: enumeration failed, status %d\n", port, status);
        } else {
            current += s->device.maxPower * 2u;
            printf("Port %u: %04x:%04x, %s speed, address %u, up to %u mA", port, s->device.vendorId,
                   s->device.productId, s->device.speed == XUH_SPEED_HIGH ? "high" : "full",
                   s->device.address, s->device.maxPower * 2u);
            status = XUH_Msc_Open(&s->msc, &s->host, &s->device);
            if (status == XUH_OK)
            {
                openCount++;
            }
            if (status == XUH_OK && s->msc.blockCount < READ_BLOCKS) {
                /* Its slots stay claimed, so it is one of the MAX_DEVICES.
                 * Its entry in storage[] is used for the next device. */
                printf(", mass storage with only %u blocks: not read\n", (unsigned)s->msc.blockCount);
            } else if (status == XUH_OK) {
                printf(", mass storage: %u blocks of %u bytes\n", (unsigned)s->msc.blockCount,
                       (unsigned)s->msc.blockSize);
                s->port = port;
                storageCount++;
            } else if (status == XUH_ERR_UNSUPPORTED) {
                /* No such interface, or a block size that is not 512 bytes */
                printf(", no mass storage that the library supports\n");
            } else {
                printf(", mass storage open failed, status %d\n", status);
            }
        }
    }
    /* Not a limit for the hub: a port that the example did not use has
     * power too */
    printf("The hub and the devices that were enumerated can take up to %u mA\n", current);
}

void UsbHost(chanend c_out[], unsigned n_out, chanend c_in[], unsigned n_in)
{
    static XUH_Host host;
    static XUH_Device device;
    static XUH_Hub hub;
    XUH_Status status;

    /* Slot 0 in each direction is the control endpoint; the rest are for
     * the class drivers of all the devices. */
    XUH_Host_Init(&host, c_out[0], c_in[0], &c_out[1], n_out - 1, &c_in[1], n_in - 1);

    printf("Waiting for a USB device\n");
    status = XUH_Host_WaitForDevice(&host, &device);
    if (status == XUH_OK) status = XUH_Hub_Open(&hub, &host, &device);
    if (status == XUH_OK) {
        /* Some bus-powered hubs also report that they have their own supply */
        printf("USB hub %04x:%04x, %s speed, %u ports, reports %s power\n", device.vendorId,
               device.productId, device.speed == XUH_SPEED_HIGH ? "high" : "full", hub.portCount,
               device.attributes & XUH_CONFIG_SELF_POWERED ? "its own" : "bus");
        enumerate_ports(&hub);
        if (storageCount) read_alone_then_together();
    } else if (status == XUH_ERR_UNSUPPORTED) {
        printf("USB device %04x:%04x is not a hub\n", device.vendorId, device.productId);
    } else {
        printf("Failed, status %d\n", status);
    }
    printf("Done\n");

    while (1);
}
