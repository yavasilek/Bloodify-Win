// Checks of speaker.c that Blood's tests can't make; run by check.sh. No sound: the only audio unit
// here is Core Audio's GenericOutput, which has no device and renders into memory.
#include <stdint.h>
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wavailability"
uint64_t mach_absolute_time(void) __attribute__((nonblocking));
#pragma clang diagnostic pop
#endif
#define REALTIME __attribute__((nonblocking))
#include "speaker.c"
#include <pthread.h>
#include <stdio.h>

#define SURE(x) do { if (!(x)) { printf("failed: %s (check.c:%d)\n", #x, __LINE__); exit(1); } } while (0)

// A writer, a caller that pauses, flushes and asks, and a "device", all at once and as fast as they
// can. Both sides of a frame are the same, so a torn one shows.
static struct sm_speaker *both;
static _Atomic bool over;
static _Atomic uint64_t took;

static void *device(void *unused) {
    float out[2 * 512];
    uint64_t at = 0;
    while (!over) {
        uint32_t n = 1 + (uint32_t)(at * 7 % 512);
        sm_speaker_pull(both, out, 2 * n, at);
        at += (uint64_t)n * 1000000000 / RATE;
        for (uint32_t i = 0; i < n; i++) SURE(out[2 * i] == out[2 * i + 1]);
        took += n;
    }
    return unused;
}

static void *asker(void *unused) {
    struct sm_speaker_state st;
    while (!over) {
        sm_speaker_state(both, 0, &st);
        SURE(st.queued <= both->size);
    }
    return unused;
}

static void stress(void) {
    both = sm_speaker_new(4096);
    sm_speaker_play(both, true);
    pthread_t a, b;
    pthread_create(&a, NULL, device, NULL);
    pthread_create(&b, NULL, asker, NULL);
    float in[2 * 300];
    uint64_t next = 1;
    for (int turn = 0; turn < 200000; turn++) {
        for (int i = 0; i < 300; i++) in[2 * i] = in[2 * i + 1] = (float)((next + i) % 8000000);
        next += sm_speaker_write(both, in, 600);
        if (turn % 997 == 0) sm_speaker_flush(both);
        if (turn % 1501 == 0) sm_speaker_play(both, false);
        if (turn % 1501 == 40) sm_speaker_play(both, true);
        if (turn % 2003 == 0) sm_speaker_volume(both, turn % 2 ? 0.5f : 1);
    }
    over = true;
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    printf("threads: %llu frames taken, %llu written\n", (unsigned long long)took, (unsigned long long)next);
    sm_speaker_free(both);
}

// Order without fades: every frame arrives once and in turn, across threads.
static _Atomic uint64_t arrived;
static void *in_order(void *unused) {
    float out[2 * 700];
    uint64_t want = 0;
    while (want < 3000000) {
        uint32_t n = (uint32_t)(both->written - both->read);
        n = n > 700 ? 700 : n; // never dry, so nothing dies away
        if (!n) continue;
        sm_speaker_pull(both, out, 2 * n, 0);
        for (uint32_t i = 0; i < n; i++, want++)
            if (want > FADE) SURE(out[2 * i] == (float)want && out[2 * i + 1] == -(float)want);
        arrived = want;
    }
    return unused;
}

static void order(void) {
    both = sm_speaker_new(5000);
    sm_speaker_play(both, true);
    pthread_t a;
    pthread_create(&a, NULL, in_order, NULL);
    float in[2 * 333];
    for (uint64_t next = 0; next < 3000000;) {
        uint64_t n = 3000000 - next < 333 ? 3000000 - next : 333;
        for (uint64_t i = 0; i < n; i++) { in[2 * i] = (float)(next + i); in[2 * i + 1] = -(float)(next + i); }
        next += sm_speaker_write(both, in, 2 * n);
    }
    pthread_join(a, NULL);
    printf("order: %llu frames, each once\n", (unsigned long long)arrived);
    sm_speaker_free(both);
}

// The real callback, called by a real audio unit that resamples to a device's rate, without a device.
static void through_unit(double rate) {
    struct sm_speaker *s = sm_speaker_new(1 << 17);
    SURE(!set_up_unit(s, kAudioUnitSubType_GenericOutput, 0));
    s->gate = true;
    AudioStreamBasicDescription d = {
        .mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32,
    };
    SURE(!AudioUnitSetProperty(s->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &d, sizeof d));
    SURE(!AudioUnitInitialize(s->unit));
    static float in[2 * 100000];
    for (int i = 0; i < 100000; i++) {
        in[2 * i] = 0.5f * sinf(2 * (float)M_PI * 1000 * (float)(i % 441) / RATE);
        in[2 * i + 1] = 0.25f;
    }
    SURE(sm_speaker_write(s, in, 200000) == 100000);
    sm_speaker_play(s, true);
    static float out[2 * 96000];
    uint32_t total = (uint32_t)rate;
    const uint64_t start = 5000000000;
    for (uint32_t done = 0; done < total; done += 512) {
        AudioUnitRenderActionFlags flags = 0;
        AudioTimeStamp t = {.mSampleTime = done, .mFlags = kAudioTimeStampSampleTimeValid | kAudioTimeStampHostTimeValid};
        t.mHostTime = (uint64_t)((double)(start + (uint64_t)(done * 1e9 / rate)) * timebase.denom / timebase.numer);
        uint32_t n = total - done < 512 ? total - done : 512;
        AudioBufferList list = {1, {{2, n * 8, out + 2 * done}}};
        SURE(!AudioUnitRender(s->unit, &flags, &t, 0, n, &list));
    }
    // The tone is there at its size and pitch, and the other side at its level.
    double re = 0, im = 0, side = 0;
    uint32_t from = total / 2, n = total / 4;
    for (uint32_t i = 0; i < n; i++) {
        double w = 2 * M_PI * 1000 * i / rate;
        re += out[2 * (from + i)] * cos(w);
        im += out[2 * (from + i)] * sin(w);
        if (fabs(out[2 * (from + i) + 1] - 0.25) > side) side = fabs(out[2 * (from + i) + 1] - 0.25);
    }
    double size = 2 * sqrt(re * re + im * im) / n;
    struct sm_speaker_state st, half;
    sm_speaker_state(s, start + 500000000, &half);
    sm_speaker_state(s, start + 1000000000, &st);
    printf("unit at %.0f Hz: tone %.5f of 0.5, level off by %.1e, taken %llu, heard %llu at half, %llu at the end\n",
           rate, size, side, (unsigned long long)s->read, (unsigned long long)half.heard, (unsigned long long)st.heard);
    SURE(fabs(size - 0.5) < 0.001 && side < 0.001 && st.underruns == 0);
    SURE(s->read >= RATE && s->read < RATE + 1500);
    SURE(half.heard > RATE / 2 - 600 && half.heard < RATE / 2 + 600);
    sm_speaker_free(s);
}

int main(void) {
    order();
    stress();
    through_unit(44100);
    through_unit(48000);
    through_unit(96000);
    puts("ok");
}
