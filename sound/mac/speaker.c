// The speaker: a ring that Blood writes and Core Audio's callback reads, and the output unit around it.
//
// Three parties, and nobody waits for the callback or makes it wait:
// - the caller's thread writes samples and sets wishes (play, volume, flush), all of them atomics;
// - Core Audio's thread runs `render`, which only copies and multiplies: no lock, no memory, no Blood;
// - `queue`, one thing at a time, opens, starts and stops the unit. `step` there looks at the wishes
//   and at the Mac's devices and does what is due; news, wishes and a timer all just call it. While
//   `gate` is shut the callback touches nothing, and only then the queue may do its work.
//
// The unit is tied to one device and never follows the default by itself. So when headphones go
// away, nothing can sound from the loudspeakers before somebody asks for it.
#include "sound_mac.h"
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <dispatch/dispatch.h>
#include <mach/mach_time.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RATE 44100
#define FADE 441  // frames of a pause, a resume and a flush: 10 ms
#define SWEEP 882 // frames for the volume from 0 to 1: 20 ms
#define TAIL 220  // frames in which the last sample dies away when nothing follows it: 5 ms
#define MOMENTS 256
#define KEPT (3 * RATE) // frames kept behind those handed over, for going back to what was heard

#define MS 1000000ull // in ns
// When another output becomes the default, it may be a choice, or the old one may be going away.
// Until this has passed the old one plays on, and if it goes in that time, that was why.
#define DOUBT (1000 * MS)
#define NAP (500 * MS)     // from the end of a pause's fade to letting the device sleep
#define TRY (100 * MS)     // between tries to start while macOS settles
#define TRIES (6000 * MS)  // how long to try
#define WATCH (500 * MS)   // a look at the device while it plays, in case no news came
#define DRAIN (1000 * MS)  // the longest wait for the last frames before a change of device

// Atomics that work on another core's cache lines side by side slow each other down.
#define APART _Alignas(128)

// Reads the marker in the checks (mac/check.sh), where the compiler then proves that `render`
// can't block.
#ifndef REALTIME
#define REALTIME
#endif

// A run of frames given to the device, and when the first of them reaches it.
struct moment {
    _Atomic uint64_t stamp; // odd while it is being written
    _Atomic uint64_t first, count, at;
};

struct sm_speaker {
    float *ring;
    uint64_t size; // frames it holds
    uint64_t room; // most frames that may lie in the ring

    // The caller's side. Counts of frames since the beginning, so they only grow.
    APART _Atomic uint64_t written;
    _Atomic uint64_t flushed; // everything before this frame is to be dropped
    _Atomic uint64_t last;    // no more is coming after this frame
    _Atomic bool playing;
    _Atomic float volume;
    _Atomic uint64_t floor; // the latest answer of `heard`

    // The callback's side.
    APART _Atomic uint64_t read;
    _Atomic uint64_t moment_count;
    _Atomic uint64_t underruns, missing;
    _Atomic bool quiet;  // has faded out
    _Atomic bool inside; // it is running right now
    _Atomic uint64_t beats; // how often it ran
    float fade;         // 0 silent, 1 open
    float level;        // the volume on its way
    float before[2];    // the last frame given out
    float tail[2];      // where the sound broke off, and how much of its dying away is left
    uint32_t tail_left;
    bool starved;
    uint64_t dropped;   // the last flush that was done
    uint64_t stamp_seen, stamp_frames;
    struct moment moments[MOMENTS];

    // Set by the queue.
    APART _Atomic bool gate;  // open: the callback may work
    _Atomic bool hold;        // fade out and wait, though the wish is to play
    _Atomic uint64_t forgotten; // moments before this one no longer count
    _Atomic bool closing, unplugged;
    _Atomic int32_t error;
    _Atomic uint64_t latency; // ns from the callback's time to the ear

    // The queue's own.
    dispatch_queue_t queue;
    dispatch_source_t timer;
    AudioUnit unit;
    AudioDeviceID device; // the one `unit` is tied to, or 0
    bool running;
    double device_rate;
    uint32_t source;
    uint64_t started_beats; // `beats` when it was started
    uint64_t doubt_since, doubt_beats; // since when another output is the default
    uint64_t doubt_frame;   // what was heard then
    uint64_t doubt_marked;
    uint64_t hold_since;
    uint64_t idle_since;
    uint64_t tries_since;
    bool moving; // starting on another device because the person chose it, not because play was pressed
    AudioObjectPropertyListenerBlock listener;
};

static mach_timebase_info_data_t timebase;

static uint64_t to_ns(uint64_t ticks) REALTIME {
    return (uint64_t)((__uint128_t)ticks * timebase.numer / timebase.denom);
}

static uint64_t now_ns(void) { return to_ns(mach_absolute_time()); }

// ---- The callback ----

static void remember(struct sm_speaker *s, uint64_t first, uint64_t count, uint64_t at) REALTIME {
    if (!count) return;
    uint64_t n = atomic_load_explicit(&s->moment_count, memory_order_relaxed);
    struct moment *m = &s->moments[n % MOMENTS];
    atomic_store_explicit(&m->stamp, 2 * n + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&m->first, first, memory_order_relaxed);
    atomic_store_explicit(&m->count, count, memory_order_relaxed);
    atomic_store_explicit(&m->at, at, memory_order_relaxed);
    atomic_store_explicit(&m->stamp, 2 * n + 2, memory_order_release);
    atomic_store_explicit(&s->moment_count, n + 1, memory_order_release);
}

// One frame towards `open`. Smooth at both ends.
static float step_fade(struct sm_speaker *s, bool open) REALTIME {
    const float step = 1.0f / FADE;
    if (open) s->fade = s->fade + step < 1 ? s->fade + step : 1;
    else s->fade = s->fade - step > 0.5f * step ? s->fade - step : 0;
    return s->fade * s->fade * (3 - 2 * s->fade);
}

static float step_level(struct sm_speaker *s, float want) REALTIME {
    const float step = 1.0f / SWEEP;
    if (s->level < want) s->level = s->level + step < want ? s->level + step : want;
    else if (s->level > want) s->level = s->level - step > want ? s->level - step : want;
    return s->level;
}

// Plays up to `n` frames from the ring, fading towards `open`; ends early when it is closed.
static uint32_t play(struct sm_speaker *s, float *out, uint64_t from, uint32_t n, bool open) REALTIME {
    float want = atomic_load_explicit(&s->volume, memory_order_relaxed);
    if (s->fade == 0) s->level = want; // nobody hears it jump
    uint32_t i = 0;
    while (i < n) {
        if (open && s->fade == 1 && s->level == want) {
            // The usual case: whole pieces.
            uint64_t at = (from + i) % s->size;
            uint64_t piece = s->size - at < n - i ? s->size - at : n - i;
            if (want == 1) memcpy(out + 2 * i, s->ring + 2 * at, piece * 8);
            else for (uint64_t k = 0; k < 2 * piece; k++) out[2 * i + k] = s->ring[2 * at + k] * want;
            i += (uint32_t)piece;
            continue;
        }
        if (!open && s->fade == 0) break;
        float gain = step_fade(s, open) * step_level(s, want);
        const float *in = s->ring + 2 * ((from + i) % s->size);
        out[2 * i] = in[0] * gain;
        out[2 * i + 1] = in[1] * gain;
        i++;
    }
    return i;
}

// Adds what is left of the tail to the frames `from` to `to`, whatever is there: silence or a new start.
static void add_tail(struct sm_speaker *s, float *out, uint32_t from, uint32_t to) REALTIME {
    for (uint32_t i = from; i < to && s->tail_left; i++) {
        float gain = (float)--s->tail_left / TAIL;
        out[2 * i] += s->tail[0] * gain;
        out[2 * i + 1] += s->tail[1] * gain;
    }
}

// The sound ends before frame `i` without having faded: its last sample shall die away, not fall.
static void break_off(struct sm_speaker *s, const float *out, uint32_t i) REALTIME {
    if (s->fade == 0) return;
    s->tail[0] = i ? out[2 * i - 2] : s->before[0];
    s->tail[1] = i ? out[2 * i - 1] : s->before[1];
    s->tail_left = TAIL;
    s->fade = 0;
}

// Fills `out` with `n` frames, the first of which reaches the device at `at` (ns).
static void render(struct sm_speaker *s, float *out, uint32_t n, uint64_t at) REALTIME {
    uint64_t read = atomic_load_explicit(&s->read, memory_order_relaxed);
    bool playing = atomic_load_explicit(&s->playing, memory_order_acquire) &&
                   !atomic_load_explicit(&s->hold, memory_order_acquire);
    // First `flushed`, then `written`: what was written is never less than what was flushed.
    uint64_t flushed = atomic_load_explicit(&s->flushed, memory_order_acquire);
    uint64_t written = atomic_load_explicit(&s->written, memory_order_acquire);

    uint32_t done = 0;
    bool dropping = flushed != s->dropped;
    if (dropping) {
        // Fade out over what is about to be dropped, then go on behind it.
        uint64_t old = flushed - read;
        uint32_t k = play(s, out, read, old < n ? (uint32_t)old : n, false);
        remember(s, read, k, at);
        add_tail(s, out, 0, k);
        done = k;
        if (s->fade == 0 || k == old) {
            break_off(s, out, k);
            read = s->dropped = flushed;
            dropping = s->starved = false;
        } else {
            read += k;
        }
    }
    if (done < n && !dropping) {
        uint64_t have = written - read;
        uint32_t want = have < n - done ? (uint32_t)have : n - done;
        uint32_t k = play(s, out + 2 * done, read, want, playing);
        remember(s, read, k, at + (uint64_t)done * 1000000000 / RATE);
        add_tail(s, out, done, done + k);
        if (k) s->starved = false;
        read += k;
        done += k;
        bool finished = atomic_load_explicit(&s->last, memory_order_relaxed) == written;
        // Before the first frame after a flush nobody misses anything yet.
        if (done < n && playing && !finished && read > flushed) {
            if (!s->starved) atomic_fetch_add_explicit(&s->underruns, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&s->missing, n - done, memory_order_relaxed);
            s->starved = true;
        }
    }
    if (done < n) {
        break_off(s, out, done);
        memset(out + 2 * done, 0, (size_t)(n - done) * 8);
        add_tail(s, out, done, n);
    }
    if (n) memcpy(s->before, out + 2 * n - 2, sizeof s->before);
    atomic_store_explicit(&s->quiet, s->fade == 0 && s->tail_left == 0, memory_order_relaxed);
    atomic_store_explicit(&s->read, read, memory_order_release);
}

static OSStatus callback(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *time, UInt32 bus,
                         UInt32 frames, AudioBufferList *list) REALTIME {
    (void)bus;
    struct sm_speaker *s = context;
    float *out = list->mBuffers[0].mData;
    // Either the queue sees `inside` and waits, or we see the gate shut.
    atomic_store(&s->inside, true);
    if (!atomic_load(&s->gate)) {
        atomic_store(&s->inside, false);
        memset(out, 0, (size_t)frames * 8);
        *flags |= kAudioUnitRenderAction_OutputIsSilence;
        return noErr;
    }
    uint64_t at = time->mFlags & kAudioTimeStampHostTimeValid ? time->mHostTime : mach_absolute_time();
    // When the unit resamples it may ask twice for one moment; the second piece comes after the first.
    if (at != s->stamp_seen) s->stamp_frames = 0;
    s->stamp_seen = at;
    uint64_t when = to_ns(at) + s->stamp_frames * 1000000000 / RATE;
    s->stamp_frames += frames;
    render(s, out, frames, when);
    if (atomic_load_explicit(&s->quiet, memory_order_relaxed) &&
        !atomic_load_explicit(&s->playing, memory_order_relaxed))
        *flags |= kAudioUnitRenderAction_OutputIsSilence;
    atomic_fetch_add_explicit(&s->beats, 1, memory_order_relaxed);
    atomic_store(&s->inside, false);
    return noErr;
}

// ---- The caller's side ----

struct sm_speaker *sm_speaker_new(uint64_t room) {
    mach_timebase_info(&timebase);
    struct sm_speaker *s = aligned_alloc(128, (sizeof *s + 127) / 128 * 128);
    if (!s) return NULL;
    memset(s, 0, sizeof *s);
    s->size = room + KEPT;
    s->ring = calloc(s->size, 8);
    if (!s->ring) { free(s); return NULL; }
    s->room = room;
    s->last = UINT64_MAX;
    s->volume = 1;
    s->quiet = true;
    return s;
}

uint64_t sm_speaker_write(struct sm_speaker *s, const float *in, size_t samples) {
    uint64_t written = atomic_load_explicit(&s->written, memory_order_relaxed);
    uint64_t used = written - atomic_load_explicit(&s->read, memory_order_acquire);
    uint64_t n = samples / 2;
    if (used >= s->room) return 0;
    if (n > s->room - used) n = s->room - used;
    uint64_t at = written % s->size, piece = s->size - at < n ? s->size - at : n;
    memcpy(s->ring + 2 * at, in, piece * 8);
    memcpy(s->ring, in + 2 * piece, (n - piece) * 8);
    atomic_store_explicit(&s->written, written + n, memory_order_release);
    return n;
}

static void soon(struct sm_speaker *s);

void sm_speaker_play(struct sm_speaker *s, bool on) {
    if (on) {
        s->unplugged = false;
        s->error = 0;
    }
    s->playing = on;
    soon(s);
}

void sm_speaker_flush(struct sm_speaker *s) {
    atomic_store_explicit(&s->flushed, atomic_load_explicit(&s->written, memory_order_relaxed), memory_order_release);
    soon(s);
}

void sm_speaker_finish(struct sm_speaker *s) { s->last = atomic_load_explicit(&s->written, memory_order_relaxed); }

void sm_speaker_volume(struct sm_speaker *s, float volume) {
    s->volume = volume > 1 ? 1 : volume > 0 ? volume : 0;
}

// The frame that sounds at `now`: the newest run that has begun by then says how far we are.
static uint64_t sounding(struct sm_speaker *s, uint64_t now) {
    uint64_t late = s->latency;
    now = now > late ? now - late : 0;
    uint64_t count = atomic_load_explicit(&s->moment_count, memory_order_acquire), oldest = 0;
    uint64_t forgotten = atomic_load_explicit(&s->forgotten, memory_order_acquire);
    for (uint64_t k = 1; k + forgotten <= count && k < MOMENTS - 8; k++) {
        struct moment *m = &s->moments[(count - k) % MOMENTS];
        uint64_t stamp = atomic_load_explicit(&m->stamp, memory_order_acquire);
        uint64_t first = atomic_load_explicit(&m->first, memory_order_relaxed);
        uint64_t frames = atomic_load_explicit(&m->count, memory_order_relaxed);
        uint64_t at = atomic_load_explicit(&m->at, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (stamp != 2 * (count - k) + 2 || atomic_load_explicit(&m->stamp, memory_order_relaxed) != stamp) break;
        if (at <= now) {
            uint64_t gone = (now - at) >= 10000000000 ? frames : (now - at) * RATE / 1000000000;
            return first + (gone < frames ? gone : frames);
        }
        oldest = first;
    }
    return oldest;
}

// The same, but never less than an answer before: a change of device changes the latency, and what was
// heard stays heard. Only `go_back` takes it back.
static uint64_t heard_by(struct sm_speaker *s, uint64_t now) {
    uint64_t floor = atomic_load(&s->floor), at;
    do {
        at = sounding(s, now);
        if (at < floor) at = floor;
    } while (!atomic_compare_exchange_strong(&s->floor, &floor, at));
    return at;
}

void sm_speaker_state(struct sm_speaker *s, uint64_t now, struct sm_speaker_state *out) {
    uint64_t at = heard_by(s, now ? now : now_ns()), flushed = s->flushed;
    // `written` last: it is never behind the others.
    uint64_t read = s->read, written = s->written;
    out->heard = at > flushed ? at - flushed : 0;
    out->queued = written - (read > flushed ? read : flushed);
    if (out->queued > s->size) out->queued = s->size; // asked beside a busy writer
    out->underruns = s->underruns;
    out->missing = s->missing;
    out->latency_ns = s->latency;
    out->error = s->error;
    out->playing = s->playing;
    out->unplugged = s->unplugged;
}

void sm_speaker_pull(struct sm_speaker *s, float *out, size_t samples, uint64_t at) {
    render(s, out, (uint32_t)(samples / 2), at);
}

// Only while no callback runs: the frames from `heard` on are to be played again. They were handed
// over, but the device never played them.
static void go_back(struct sm_speaker *s, uint64_t heard) {
    uint64_t read = s->read, most = s->size - s->room;
    if (heard + most < read) heard = read - most;
    if (heard > read) heard = read;
    // A flush was before or after it all; what it drops stays dropped.
    if (heard < s->dropped) heard = s->dropped;
    s->forgotten = s->moment_count;
    s->floor = heard;
    if (s->dropped != s->flushed) heard = s->dropped = s->flushed;
    s->read = heard;
    s->fade = 0;
    s->tail_left = 0;
    s->before[0] = s->before[1] = 0;
    s->starved = false;
    s->quiet = true;
}

void sm_speaker_unplug(struct sm_speaker *s) {
    s->playing = false;
    s->unplugged = true;
    go_back(s, heard_by(s, now_ns()));
}

// ---- The queue's side ----

static void step(struct sm_speaker *s);
static void end(struct sm_speaker *s);

#ifndef FAKE_QUEUE // the checks bring their own, with a clock that they set
static void soon(struct sm_speaker *s) {
    if (s->queue) dispatch_async(s->queue, ^{ step(s); });
}

// Calls `step` again after `ns`; a later call replaces it.
static void again(struct sm_speaker *s, uint64_t ns) {
    dispatch_source_set_timer(s->timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)ns), DISPATCH_TIME_FOREVER, ns / 10);
}

static void open_queue(struct sm_speaker *s) {
    s->queue = dispatch_queue_create("blood.sound.speaker", DISPATCH_QUEUE_SERIAL);
    s->timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, s->queue);
    dispatch_source_set_event_handler(s->timer, ^{ step(s); });
    dispatch_source_set_timer(s->timer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, 0);
    dispatch_resume(s->timer);
}

static void close_queue(struct sm_speaker *s) {
    dispatch_sync(s->queue, ^{
        end(s);
        dispatch_source_cancel(s->timer);
    });
    dispatch_sync(s->queue, ^{}); // what was already waiting
    dispatch_release(s->timer);
    dispatch_release(s->queue);
}
#endif

static OSStatus get(AudioObjectID object, AudioObjectPropertySelector what, AudioObjectPropertyScope scope, void *out,
                    UInt32 size) {
    AudioObjectPropertyAddress a = {what, scope, kAudioObjectPropertyElementMain};
    return object ? AudioObjectGetPropertyData(object, &a, 0, NULL, &size, out) : kAudioHardwareBadObjectError;
}

static uint32_t get_u32(AudioObjectID object, AudioObjectPropertySelector what, AudioObjectPropertyScope scope) {
    UInt32 v = 0;
    return get(object, what, scope, &v, sizeof v) ? 0 : v;
}

static AudioDeviceID default_device(void) {
    return get_u32(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal);
}

// Whatever is wrong with asking it, a device that doesn't say it lives doesn't.
static bool is_there(AudioDeviceID device) {
    return get_u32(device, kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal) != 0;
}

static uint32_t source_of(AudioDeviceID device) {
    return get_u32(device, kAudioDevicePropertyDataSource, kAudioObjectPropertyScopeOutput);
}

static double rate_of(AudioDeviceID device) {
    double rate = 0;
    return get(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, &rate, sizeof rate) ? 0 : rate;
}

static const AudioObjectPropertyAddress device_news[] = {
    {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
    {kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
    {kAudioDevicePropertyDataSource, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain},
};
static const AudioObjectPropertyAddress system_news[] = {
    {kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
    {kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
};

static void listen(struct sm_speaker *s, AudioObjectID object, bool on) {
    bool system = object == kAudioObjectSystemObject;
    const AudioObjectPropertyAddress *news = system ? system_news : device_news;
    size_t n = system ? 2 : 3;
    for (size_t i = 0; i < n; i++) {
        if (on) AudioObjectAddPropertyListenerBlock(object, &news[i], s->queue, s->listener);
        else AudioObjectRemovePropertyListenerBlock(object, &news[i], s->queue, s->listener);
    }
}

// Reads what `heard` needs. The callback's time is when its first frame reaches the device; behind
// that lie the device's own delay, its stream's and the unit's resampler.
static void measure(struct sm_speaker *s) {
    uint64_t frames = get_u32(s->device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput);
    AudioStreamID streams[16];
    UInt32 size = sizeof streams;
    AudioObjectPropertyAddress a = {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput,
                                    kAudioObjectPropertyElementMain};
    if (!AudioObjectGetPropertyData(s->device, &a, 0, NULL, &size, streams) && size >= sizeof streams[0])
        frames += get_u32(streams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal);
    Float64 unit = 0;
    size = sizeof unit;
    if (s->unit) AudioUnitGetProperty(s->unit, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &unit, &size);
    s->latency = (uint64_t)(((s->device_rate > 0 ? (double)frames / s->device_rate : 0) + unit) * 1e9);
}

// After this no callback touches anything, whatever the device still does.
static void shut(struct sm_speaker *s) {
    atomic_store(&s->gate, false);
    for (int i = 0; i < 200 && atomic_load(&s->inside); i++) usleep(500);
}

// Lets go of the device. What it was given and never played will be played again.
static void drop_unit(struct sm_speaker *s, uint64_t heard) {
    shut(s);
    go_back(s, heard);
    // Of a device that is gone all of this may fail, and that's all right.
    if (s->unit) {
        AudioOutputUnitStop(s->unit);
        AudioUnitUninitialize(s->unit);
        AudioComponentInstanceDispose(s->unit);
    }
    if (s->device) listen(s, s->device, false);
    s->unit = NULL;
    s->device = 0;
    s->running = s->hold = false;
    s->doubt_since = 0;
}

static OSStatus set_up_unit(struct sm_speaker *s, OSType kind, AudioDeviceID device) {
    AudioComponentDescription d = {kAudioUnitType_Output, kind, kAudioUnitManufacturer_Apple, 0, 0};
    AudioComponent c = AudioComponentFindNext(NULL, &d);
    if (!c) return kAudioUnitErr_FailedInitialization;
    OSStatus e = AudioComponentInstanceNew(c, &s->unit);
    AudioStreamBasicDescription ours = {
        .mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32,
    };
    AURenderCallbackStruct call = {callback, s};
    if (!e && device)
        e = AudioUnitSetProperty(s->unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &device, sizeof device);
    if (!e) e = AudioUnitSetProperty(s->unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &ours, sizeof ours);
    if (!e) e = AudioUnitSetProperty(s->unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &call, sizeof call);
    return e;
}

static OSStatus open_unit(struct sm_speaker *s, AudioDeviceID device) {
    if (!is_there(device)) return kAudioHardwareBadObjectError;
    s->device = device;
    listen(s, device, true);
    s->device_rate = rate_of(device);
    s->source = source_of(device);
    OSStatus e = set_up_unit(s, kAudioUnitSubType_HALOutput, device);
    if (!e) e = AudioUnitInitialize(s->unit);
    if (!e) measure(s);
    return e;
}

static OSStatus start(struct sm_speaker *s) {
    s->started_beats = s->beats;
    atomic_store(&s->gate, true);
    OSStatus e = AudioOutputUnitStart(s->unit);
    s->running = !e;
    if (e) shut(s);
    return e;
}

// The device went away under the music: pause, and keep what wasn't heard.
static void lost(struct sm_speaker *s, uint64_t heard) {
    // Someone who pressed play and got a device that was just going never heard it: that is no
    // pause, but another try.
    bool played = s->running && s->beats != s->started_beats;
    if (s->playing && (played || s->moving)) {
        s->playing = false;
        s->unplugged = true;
    }
    drop_unit(s, heard);
}

// One look at everything, and the next thing done.
static void step(struct sm_speaker *s) {
    if (s->closing) return;
    uint64_t now = now_ns();

    // 1. Is our device still there, and still what it was?
    if (s->device) {
        const uint32_t phones = 'hdpn'; // on Macs where the socket and the loudspeakers are one device
        bool gone = !is_there(s->device) || (s->source == phones && source_of(s->device) != phones);
        if (gone) lost(s, s->doubt_since ? s->doubt_frame : heard_by(s, now));
    }

    // 2. Is another one the default now? No answer means: ours is going, or nothing has changed.
    AudioDeviceID chosen = default_device();
    bool other = s->device && chosen && chosen != s->device;
    if (!other || !s->playing) s->doubt_since = 0;
    if (other && s->running && s->playing && !s->hold) {
        if (!s->doubt_since) {
            s->doubt_since = now;
            s->doubt_frame = heard_by(s, now);
            s->doubt_marked = 0;
        }
        uint64_t since = s->doubt_marked ? s->doubt_marked : s->doubt_since;
        if (now - since < DOUBT / 2) {
            again(s, DOUBT / 2 - (now - since));
            return;
        }
        if (!s->doubt_marked) {
            // In the second half its callback has to go on, or it is gone and just doesn't say so.
            s->doubt_marked = now;
            s->doubt_beats = s->beats;
            again(s, DOUBT / 2);
            return;
        }
        if (s->beats == s->doubt_beats) lost(s, s->doubt_frame);
        else { s->hold = true; s->hold_since = now; } // their choice: off to the new one
    }
    if (s->running && s->playing && !s->hold && s->device_rate != rate_of(s->device)) {
        s->hold = true; // the same device, but the unit has to be made anew
        s->hold_since = now;
    }

    // 3. On the way to another device: fade, let the last frames be heard, let go.
    if (s->hold) {
        if ((!s->quiet || heard_by(s, now) < s->read) && now - s->hold_since < DRAIN) {
            again(s, 10 * MS);
            return;
        }
        drop_unit(s, heard_by(s, now));
        s->moving = s->playing;
    }

    // 4. Play, if that is the wish.
    if (s->playing && !s->running) {
        s->idle_since = 0;
        chosen = default_device();
        OSStatus e = chosen ? open_unit(s, chosen) : kAudioHardwareBadDeviceError;
        if (!e) e = start(s);
        if (e) {
            bool gone = e == kAudioHardwareBadObjectError || e == kAudioHardwareBadDeviceError || !is_there(chosen);
            drop_unit(s, heard_by(s, now));
            if (!s->tries_since) s->tries_since = now;
            if (gone && s->moving) {
                s->playing = false;
                s->unplugged = true;
            } else if (now - s->tries_since < TRIES) {
                again(s, TRY);
                return;
            } else {
                s->error = e;
                s->playing = false;
            }
        }
        s->tries_since = 0;
    }
    if (!s->playing) {
        s->tries_since = 0;
        s->moving = false;
    }
    if (s->running && s->playing) {
        s->idle_since = 0;
        if (s->beats != s->started_beats) s->moving = false; // it has arrived
        again(s, WATCH);
        return;
    }

    // 5. Paused: let the fade reach the ear, then let the device sleep.
    if (s->running) {
        if (!s->idle_since) s->idle_since = now;
        uint64_t nap = NAP + s->latency, waited = now - s->idle_since;
        if (waited < nap) {
            again(s, nap - waited);
            return;
        }
        drop_unit(s, heard_by(s, now));
    }
    s->idle_since = 0;
    // No callback to do it: drop what was flushed here.
    if (s->dropped != s->flushed) go_back(s, s->flushed);
}

static void end(struct sm_speaker *s) {
    listen(s, kAudioObjectSystemObject, false);
    drop_unit(s, s->floor);
}

int32_t sm_speaker_connect(struct sm_speaker *s) {
    AudioDeviceID device = default_device();
    if (!device) return kAudioHardwareBadDeviceError;
    // Only to know the delay before the first sound; `step` opens it again when it is to play.
    s->device = device;
    s->device_rate = rate_of(device);
    open_queue(s);
    s->listener = Block_copy(^(UInt32 n, const AudioObjectPropertyAddress *what) {
        (void)n;
        (void)what;
        step(s);
    });
    measure(s);
    s->device = 0;
    listen(s, kAudioObjectSystemObject, true);
    return 0;
}

void sm_speaker_free(struct sm_speaker *s) {
    if (!s) return;
    if (s->listener) {
        s->playing = false;
        // A fade, not a click, if it was playing.
        for (int i = 0; i < 6 && s->gate && !s->quiet; i++) usleep(10000);
        s->closing = true;
        close_queue(s);
        Block_release(s->listener);
    }
    if (s->unit) {
        AudioUnitUninitialize(s->unit);
        AudioComponentInstanceDispose(s->unit);
    }
    free(s->ring);
    free(s);
}
