#include <stdio.h>
#include <stdlib.h>
#include "uac2.h"

enum { PACKETS = 16000, UNITY = 65536 };

static uint32_t playback[MAX_FRAMES * CHANNELS];
static uint32_t capture[XUH_ISO_IN_BUFFER_BYTES / 4];
static uint32_t feedback[XUH_ISO_IN_BUFFER_BYTES / 4];

typedef struct {
    unsigned count, first, last, gaps, errors;
    int first_error;
} Statistics;

#ifdef UAC2_LOOPBACK
/* Keep the pattern in the upper 24 bits. The frame number fits in 17 bits
 * for the entire run. No sample is zero, even on channel zero. */
static uint32_t sample(unsigned frame, unsigned channel)
{
    return ((channel + 1) << 25) | (frame << 8);
}

static unsigned checked, mismatches, silence;
static unsigned first_frame, first_channel;
static uint32_t first_expected, first_received;

static void compare(unsigned ch, uint32_t expected, uint32_t received)
{
    if (expected == received) return;
    if (!mismatches) {
        first_frame = silence + checked;
        first_channel = ch;
        first_expected = expected;
        first_received = received;
    }
    ++mismatches;
}

static void check_frame(const uint32_t *data)
{
    /* Allow silence while the playback FIFO and I2S path fill. */
    if (!checked && !data[0]) {
        for (unsigned ch = 1; ch < CHANNELS; ++ch) compare(ch, 0, data[ch]);
        ++silence;
        return;
    }
    for (unsigned ch = 0; ch < CHANNELS; ++ch)
        compare(ch, sample(checked, ch), data[ch]);
    ++checked;
}

static int check_signal(void)
{
    printf("Loopback frames %u startup silence %u mismatched samples %u\n",
           checked, silence, mismatches);
    if (mismatches)
        printf("First mismatch at capture frame %u channel %u: expected %08x got %08x\n",
               first_frame, first_channel + 1, (unsigned)first_expected, (unsigned)first_received);
    return mismatches || silence > RATE / 100 || !checked; /* Allow 10 ms to prime. */
}
#else
/* One period of a 1 kHz sine at 48 kHz. The other six channels stay silent. */
static uint32_t sample(unsigned frame, unsigned channel)
{
    static const int16_t sine[48] = {
            0,  267,  530,  784, 1024, 1247, 1448, 1625, 1774, 1892, 1978, 2030,
         2048, 2030, 1978, 1892, 1774, 1625, 1448, 1247, 1024,  784,  530,  267,
            0, -267, -530, -784,-1024,-1247,-1448,-1625,-1774,-1892,-1978,-2030,
        -2048,-2030,-1978,-1892,-1774,-1625,-1448,-1247,-1024, -784, -530, -267
    };
    return channel < 2 ? (uint32_t)sine[frame % 48] << 16 : 0;
}

static unsigned peak[2], crossings[2], negative[2];

static void check_frame(const uint32_t *data)
{
    for (unsigned ch = 0; ch < 2; ++ch) {
        int value = (int32_t)data[ch] >> 16;
        unsigned magnitude = (unsigned)abs(value);
        if (magnitude > peak[ch]) peak[ch] = magnitude;
        if (value < -64) negative[ch] = 1;
        if (value > 64 && negative[ch]) {
            ++crossings[ch];
            negative[ch] = 0;
        }
    }
}

static int check_signal(void)
{
    printf("Capture peaks %u %u, rising crossings %u %u\n",
           peak[0], peak[1], crossings[0], crossings[1]);
    return 0; /* No external signal required for the USB test. */
}
#endif

static void record(Statistics *s, XUH_Ep ep, unsigned period, int result)
{
    unsigned tick = XUH_GetTransferTick(ep);
    if (!s->count) s->first = tick;
    else if (tick - s->last != period) ++s->gaps;
    s->last = tick;
    ++s->count;
    if (result < 0) {
        if (!s->errors) s->first_error = result;
        ++s->errors;
    }
}

static void report(const char *name, const Statistics *s)
{
    printf("%s: %u packets ticks %u..%u gaps %u errors %u first %d\n",
           name, s->count, s->first, s->last, s->gaps, s->errors, s->first_error);
}

static int stream(const Audio *audio)
{
    const Statistics empty = {0, 0, 0, 0, 0, 0};
    Statistics out = empty, in = empty, fb = empty;
    unsigned speed = NOMINAL * UNITY, fraction = 0;
    unsigned min_speed = ~0u, max_speed = 0, bad_fb = 0, bad_in = 0;
    unsigned sent = 0, received = 0;
    int active_out = 0, active_in = 0, active_fb = 0;
    int status = 0;

    /* Each slot has its own lifetime. On submission failure drain any other
     * packets before switching the interfaces back to zero bandwidth. */
    do {
        if (active_fb) {
            int n = XUH_PollTransfer(audio->feedback);
            if (n != XUH_XFER_PENDING) {
                active_fb = 0;
                record(&fb, audio->feedback, FB_PERIOD, n);
                if (n == 4 && feedback[0] >= NOMINAL * UNITY - UNITY / 100 &&
                    feedback[0] <= NOMINAL * UNITY + UNITY / 100) {
                    speed = feedback[0];
                    if (speed < min_speed) min_speed = speed;
                    if (speed > max_speed) max_speed = speed;
                } else ++bad_fb;
            }
        }
        if (active_out) {
            int n = XUH_PollTransfer(audio->out);
            if (n != XUH_XFER_PENDING) {
                active_out = 0;
                record(&out, audio->out, 1, n);
            }
        }
        if (active_in) {
            int n = XUH_PollTransfer(audio->in);
            if (n != XUH_XFER_PENDING) {
                active_in = 0;
                record(&in, audio->in, 1, n);
                if (n < (NOMINAL - 1) * FRAME_BYTES || n > MAX_FRAMES * FRAME_BYTES ||
                    n % FRAME_BYTES) {
                    ++bad_in;
                } else {
                    received += (unsigned)n / FRAME_BYTES;
                    for (unsigned i = 0; i < (unsigned)n / 4; i += CHANNELS)
                        check_frame(capture + i);
                }
            }
        }
        if (!status && !active_out && out.count < PACKETS) {
            /* HS explicit feedback is 16.16 sample frames per microframe. */
            fraction += speed;
            unsigned frames = fraction >> 16;
            fraction &= UNITY - 1;
            for (unsigned i = 0; i < frames; ++i)
                for (unsigned ch = 0; ch < CHANNELS; ++ch)
                    playback[i * CHANNELS + ch] = sample(sent + i, ch);
            status = XUH_SubmitOut(audio->out, (uint8_t *)playback, frames * FRAME_BYTES);
            active_out = !status;
            if (active_out) sent += frames;
        }
        if (!status && !active_in && in.count < PACKETS) {
            status = XUH_SubmitIn(audio->in, (uint8_t *)capture);
            active_in = !status;
        }
        if (!status && !active_fb && fb.count < PACKETS / FB_PERIOD) {
            status = XUH_SubmitIn(audio->feedback, (uint8_t *)feedback);
            active_fb = !status;
        }
    } while (active_in || active_out || active_fb);

    report("OUT", &out);
    report("IN", &in);
    report("Feedback", &fb);
    printf("Frames OUT %u IN %u, invalid IN %u feedback %u, feedback Q16 %u..%u\n",
           sent, received, bad_in, bad_fb, min_speed, max_speed);
    if (status) return status;
    return check_signal() || out.gaps || in.gaps || fb.gaps ||
           out.errors || in.errors || fb.errors || bad_in || bad_fb ||
           abs((int)received - PACKETS * NOMINAL) > PACKETS / 100;
}

void exercise(chanend c_out[2], chanend c_in[3])
{
    XUH_Host host;
    XUH_Device device;
    Audio audio;
    XUH_Host_Init(&host, c_out[0], c_in[0], c_out + 1, 1, c_in + 1, 2);
    XUH_Status status = XUH_Host_WaitForDevice(&host, &device);
    if (status != XUH_OK) {
        printf("FAIL: enumeration %d\n", status);
        exit(1);
    }
    printf("USB %04x:%04x, speed %u, %u interfaces including alternates\n",
           device.vendorId, device.productId, device.speed, device.interfaceCount);
    status = audio_start(&audio, &host, &device);
    if (status != XUH_OK) {
        printf("FAIL: UAC2 start %d\n", status);
        exit(1);
    }
    int result = stream(&audio);
    status = audio_stop(&audio, &host);
    if (result || status != XUH_OK) {
        printf("FAIL: UAC2 stream %d stop %d\n", result, status);
        exit(1);
    }
#ifdef UAC2_LOOPBACK
    puts("PASS: UAC2 loopback 48000 Hz");
#else
    puts("PASS: UAC2 duplex 48000 Hz");
#endif
    exit(0);
}
