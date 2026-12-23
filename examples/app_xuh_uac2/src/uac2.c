#include <stdio.h>
#include "uac2.h"

enum {
    AUDIO = 1, CONTROL = 1, STREAMING = 2, UAC2 = 0x20,
    INTERFACE = 4, CS_INTERFACE = 0x24,
    CLOCK_SOURCE = 10, AS_GENERAL = 1, FORMAT_TYPE = 2,
    ISO_ASYNC = 0x05, ISO_FEEDBACK = 0x11,
    CUR = 1, SAM_FREQ = 0x0100, SET_INTERFACE = 11
};

/* The host records standard descriptors. Read configuration zero again for
 * the clock source and the PCM format of each selected alternate setting. */
static XUH_Status check_format(XUH_Host *host, const Audio *audio, unsigned control,
                               unsigned *clockIndex)
{
    uint8_t config[XUH_CONFIG_DESC_MAX];
    unsigned size;
    XUH_Status status = XUH_Host_ControlIn(host, 0x80, 6, 0x0200, 0, config,
                                           sizeof(config), &size);
    if (status != XUH_OK) return status;
    if (size < 9 || config[0] != 9 || config[1] != 2 ||
        size != (config[2] | (unsigned)config[3] << 8))
        return XUH_ERR_PROTOCOL;

    unsigned stream = 0, pcm = 0, subslots = 0;
    int ac = 0;
    *clockIndex = 0;
    for (unsigned i = 0; i < size; i += config[i]) {
        const uint8_t *d = config + i;
        if (d[0] < 2 || d[0] > size - i) return XUH_ERR_PROTOCOL;
        if (d[1] == INTERFACE) {
            if (d[0] < 9) return XUH_ERR_PROTOCOL;
            ac = d[2] == control && d[3] == 0;
            stream = 0;
            if (d[3] == 1 && d[2] == audio->playback) stream = 1;
            if (d[3] == 1 && d[2] == audio->capture) stream = 2;
        } else if (d[1] == CS_INTERFACE) {
            if (d[0] < 3) return XUH_ERR_PROTOCOL;
            if (ac && d[2] == CLOCK_SOURCE) {
                if (d[0] < 8 || !d[3]) return XUH_ERR_PROTOCOL;
                /* Only the single programmable internal clock profile. */
                if (*clockIndex || (d[4] & 3) != 3 || (d[5] & 3) != 3)
                    return XUH_ERR_UNSUPPORTED;
                *clockIndex = ((unsigned)d[3] << 8) | control;
            } else if (stream && d[2] == AS_GENERAL) {
                if (d[0] < 16) return XUH_ERR_PROTOCOL;
                if (d[5] == 1 && (d[6] & 1) && d[10] == CHANNELS) pcm |= stream;
            } else if (stream && d[2] == FORMAT_TYPE) {
                if (d[0] < 6) return XUH_ERR_PROTOCOL;
                if (d[3] == 1 && d[4] == 4 && (d[5] == 24 || d[5] == 32))
                    subslots |= stream;
            }
        }
    }
    return *clockIndex && pcm == 3 && subslots == 3 ? XUH_OK : XUH_ERR_UNSUPPORTED;
}

static XUH_Status bind_iso(XUH_Host *host, const XUH_EndpointInfo *ep, XUH_Ep *slot)
{
    XUH_Status status = XUH_Host_ClaimEndpoint(host, ep->address, slot);
    if (status != XUH_OK) return status;
    if (XUH_ConfigureIsoEndpoint(*slot, ep->maxPacketSize, ep->interval))
        return XUH_ERR_UNSUPPORTED;
    return XUH_OK;
}

static XUH_Status set_alt(XUH_Host *host, unsigned interface, unsigned alt)
{
    return XUH_Host_ControlNoData(host, 0x01, SET_INTERFACE, alt, interface);
}

XUH_Status audio_start(Audio *audio, XUH_Host *host, const XUH_Device *device)
{
    int ac = XUH_Device_FindInterface(device, AUDIO, CONTROL, UAC2);
    if (ac < 0 || device->speed != XUH_SPEED_HIGH) return XUH_ERR_UNSUPPORTED;
    const XUH_EndpointInfo *out = NULL, *in = NULL, *fb = NULL;
    unsigned fbInterface = 0;
    for (unsigned i = 0; i < device->interfaceCount; ++i) {
        const XUH_InterfaceInfo *itf = &device->interfaces[i];
        if (itf->classCode != AUDIO || itf->subClass != STREAMING ||
            itf->protocol != UAC2 || itf->alternate != 1) continue;
        for (unsigned j = 0; j < itf->endpointCount; ++j) {
            const XUH_EndpointInfo *ep = &itf->endpoints[j];
            if (ep->attributes == ISO_FEEDBACK && (ep->address & XUH_DIR_IN)) {
                if (fb || ep->interval != FB_INTERVAL || ep->maxPacketSize != 4)
                    return XUH_ERR_UNSUPPORTED;
                fb = ep;
                fbInterface = itf->number;
            } else if (ep->attributes == ISO_ASYNC) {
                if (ep->interval != 1 || ep->maxPacketSize < MAX_FRAMES * FRAME_BYTES)
                    return XUH_ERR_UNSUPPORTED;
                if (ep->address & XUH_DIR_IN) {
                    if (in) return XUH_ERR_UNSUPPORTED;
                    in = ep;
                    audio->capture = itf->number;
                } else {
                    if (out) return XUH_ERR_UNSUPPORTED;
                    out = ep;
                    audio->playback = itf->number;
                }
            }
        }
    }
    if (!in || !out || !fb || fbInterface != audio->playback ||
        audio->capture == audio->playback || in->address == fb->address)
        return XUH_ERR_UNSUPPORTED;

    unsigned clockIndex;
    XUH_Status status = check_format(host, audio, device->interfaces[ac].number, &clockIndex);
    if (status != XUH_OK) return status;
    status = bind_iso(host, out, &audio->out);
    if (status != XUH_OK) return status;
    status = bind_iso(host, in, &audio->in);
    if (status != XUH_OK) return status;
    status = bind_iso(host, fb, &audio->feedback);
    if (status != XUH_OK) return status;

    /* XCORE and UAC2 both use little-endian sample rates. */
    uint32_t rate = RATE;
    unsigned received;
    status = XUH_Host_ControlOut(host, 0x21, CUR, SAM_FREQ, clockIndex,
                                 (const uint8_t *)&rate, sizeof(rate));
    if (status != XUH_OK) return status;
    status = XUH_Host_ControlIn(host, 0xa1, CUR, SAM_FREQ, clockIndex,
                                (uint8_t *)&rate, sizeof(rate), &received);
    if (status != XUH_OK) return status;
    if (received != sizeof(rate) || rate != RATE) return XUH_ERR_PROTOCOL;
    printf("UAC2: clock %u, %u Hz, OUT %02x IN %02x feedback %02x\n",
           clockIndex >> 8, (unsigned)rate, out->address, in->address, fb->address);
    status = set_alt(host, audio->capture, 1);
    if (status != XUH_OK) return status;
    status = set_alt(host, audio->playback, 1);
    if (status != XUH_OK) set_alt(host, audio->capture, 0);
    return status;
}

XUH_Status audio_stop(const Audio *audio, XUH_Host *host)
{
    XUH_Status playback = set_alt(host, audio->playback, 0);
    XUH_Status capture = set_alt(host, audio->capture, 0);
    return playback != XUH_OK ? playback : capture;
}
