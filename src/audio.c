#include "audio.h"

#include <ao/ao.h>
#include <math.h>
#include <pthread.h>
#include <sndfile.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "i18n.h"
#include "util.h"

#define SYNTH_RATE 44100
#define SYNTH_FREQ 880.0
#define SYNTH_LONG_MS 600
#define SYNTH_SHORT_MS 150
#define SYNTH_AMPL 9000

/* Longest .wav accepted (it is loaded whole into memory). */
#define MAX_SOUND_SECONDS 60

/* Silence written before the sound when it was NOT prepared ahead of time
 * (audio_play). Headphones (Bluetooth especially, on macOS in particular)
 * put the output device to sleep when idle and take a few hundred ms to wake
 * up: without the lead-in, a short sound ends before the device is ready and
 * all that comes out is a click. audio_prepare() avoids this delay by
 * opening the device before the event instead. */
#define LEAD_IN_MS 500

/* Silence written after every sound: keeps ao_close() from cutting off the
 * end of the buffer on drivers that do not fully drain it. */
#define TAIL_MS    250

/* Scheduled playback: silence is written in chunks of CHUNK_MS, never more
 * than AHEAD_MS ahead of real time. Staying ahead avoids underruns (which
 * would shift the sound later); not going further ahead keeps
 * audio_cancel() effective until shortly before the deadline even on
 * drivers whose buffer would accept all the silence at once. */
#define CHUNK_MS   20
#define AHEAD_MS   200

struct audio {
    bool enabled;
    bool ok;          /* libao initialized */
    char *dir;        /* sounds folder (expanded) or NULL */
    int   driver_id;

    pthread_t thread;
    pthread_mutex_t mtx;
    pthread_cond_t cond;
    bool running;
    int  pending;          /* pending sound_id_t, or -1 */
    long pending_deadline; /* CLOCK_MONOTONIC ms, or -1 = play now */
    unsigned cancel_seq;   /* bumped by audio_cancel() */
};

/* A sound loaded into memory, ready to be written to a device. */
typedef struct {
    short *data;
    long   frames;
    int    rate;
    int    channels;
} sound_t;

static long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* Loading                                                            */
/* ------------------------------------------------------------------ */

static const char *sound_filename(sound_id_t id) {
    switch (id) {
        case SOUND_TIMER_END:    return "timer_end.wav";
        case SOUND_POMODORO_END: return "pomodoro_end.wav";
        case SOUND_BREAK_END:    return "break_end.wav";
        default:                 return NULL;
    }
}

static bool is_long_sound(sound_id_t id) {
    return id == SOUND_TIMER_END;
}

/* Loads a .wav file. Returns true on success. */
static bool load_file(const char *path, sound_t *s) {
    SF_INFO info;
    memset(&info, 0, sizeof info);
    SNDFILE *sf = sf_open(path, SFM_READ, &info);
    if (!sf) return false;
    if (info.channels <= 0 || info.samplerate <= 0 || info.frames <= 0 ||
        info.frames > (sf_count_t)info.samplerate * MAX_SOUND_SECONDS) {
        sf_close(sf);
        return false;
    }
    s->rate = info.samplerate;
    s->channels = info.channels;
    s->data = xmalloc(sizeof(short) * (size_t)info.frames * (size_t)info.channels);
    s->frames = (long)sf_readf_short(sf, s->data, info.frames);
    sf_close(sf);
    if (s->frames <= 0) { free(s->data); s->data = NULL; return false; }
    return true;
}

/* Generates a triangular tone (fallback). */
static void load_synth(sound_t *s, bool longer) {
    int ms = longer ? SYNTH_LONG_MS : SYNTH_SHORT_MS;
    int total = SYNTH_RATE * ms / 1000;
    s->rate = SYNTH_RATE;
    s->channels = 1;
    s->frames = total;
    s->data = xmalloc(sizeof(short) * (size_t)total);

    double period = SYNTH_RATE / SYNTH_FREQ;
    int fade = SYNTH_RATE / 100; /* 10 ms */
    for (int i = 0; i < total; i++) {
        /* Triangular wave in [-1,1]. */
        double phase = fmod(i / period, 1.0);
        double tri = 4.0 * fabs(phase - 0.5) - 1.0;
        /* Simple attack/decay envelope to avoid clicks. */
        double env = 1.0;
        if (i < fade) env = (double)i / fade;
        else if (i > total - fade) env = (double)(total - i) / fade;
        s->data[i] = (short)(tri * env * SYNTH_AMPL);
    }
}

static void load_sound(audio_t *a, sound_id_t id, sound_t *s) {
    memset(s, 0, sizeof *s);
    const char *fname = sound_filename(id);
    if (a->dir && fname) {
        size_t n = strlen(a->dir) + 1 + strlen(fname) + 1;
        char *path = xmalloc(n);
        snprintf(path, n, "%s/%s", a->dir, fname);
        bool loaded = load_file(path, s);
        free(path);
        if (loaded) return;
    }
    load_synth(s, is_long_sound(id));
}

/* ------------------------------------------------------------------ */
/* Playback                                                           */
/* ------------------------------------------------------------------ */

/* Writes `frames` frames of silence to an open device. */
static void write_silence(ao_device *dev, const sound_t *s, long frames) {
    if (frames <= 0) return;
    size_t bytes = (size_t)frames * (size_t)s->channels * sizeof(short);
    char *zeros = calloc(1, bytes);
    if (!zeros) return;
    ao_play(dev, zeros, (uint_32)bytes);
    free(zeros);
}

static long ms_to_frames(const sound_t *s, long ms) {
    return (long)((long long)s->rate * ms / 1000);
}

/* Waits until CLOCK_MONOTONIC reaches `target_ms`. Returns false if the
 * scheduled sound was cancelled (or the module is shutting down) meanwhile. */
static bool wait_until(audio_t *a, long target_ms, unsigned seq) {
    pthread_mutex_lock(&a->mtx);
    for (;;) {
        if (!a->running || a->cancel_seq != seq) break;
        long rem = target_ms - mono_ms();
        if (rem <= 0) break;
        /* pthread_cond_timedwait takes a CLOCK_REALTIME deadline. */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += rem / 1000;
        ts.tv_nsec += (rem % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&a->cond, &a->mtx, &ts);
    }
    bool ok = a->running && a->cancel_seq == seq;
    pthread_mutex_unlock(&a->mtx);
    return ok;
}

/* Plays `id`. With deadline_ms < 0 it plays now (after LEAD_IN_MS of
 * silence); otherwise the sound starts at deadline_ms, unless it is
 * cancelled first. */
static void do_play(audio_t *a, sound_id_t id, long deadline_ms, unsigned seq) {
    sound_t s;
    load_sound(a, id, &s);

    ao_sample_format fmt;
    memset(&fmt, 0, sizeof fmt);
    fmt.bits = 16;
    fmt.channels = s.channels;
    fmt.rate = s.rate;
    fmt.byte_format = AO_FMT_NATIVE;

    ao_device *dev = ao_open_live(a->driver_id, &fmt, NULL);
    if (!dev) { free(s.data); return; }

    if (deadline_ms < 0) {
        write_silence(dev, &s, ms_to_frames(&s, LEAD_IN_MS));
    } else {
        /* Stream silence up to the deadline. The device consumes samples at
         * its own clock, so the sound comes out after exactly this much
         * silence (plus the fixed output latency), whatever the size of the
         * driver's buffer. If opening the device took past the deadline,
         * the sound plays right away. */
        long t0 = mono_ms();
        long lead = deadline_ms - t0;
        long total = lead > 0 ? ms_to_frames(&s, lead) : 0;
        long chunk = ms_to_frames(&s, CHUNK_MS);
        long written = 0;
        while (written < total) {
            long at = t0 + (long)((long long)written * 1000 / s.rate);
            if (!wait_until(a, at - AHEAD_MS, seq)) goto cancelled;
            long n = total - written < chunk ? total - written : chunk;
            write_silence(dev, &s, n);
            written += n;
        }
        if (!wait_until(a, deadline_ms - AHEAD_MS, seq)) goto cancelled;
    }

    ao_play(dev, (char *)s.data,
            (uint_32)((size_t)s.frames * (size_t)s.channels * sizeof(short)));
    write_silence(dev, &s, ms_to_frames(&s, TAIL_MS));

cancelled:
    ao_close(dev);
    free(s.data);
}

/* ------------------------------------------------------------------ */
/* Thread                                                             */
/* ------------------------------------------------------------------ */

static void *audio_thread(void *arg) {
    audio_t *a = arg;
    pthread_mutex_lock(&a->mtx);
    while (a->running) {
        while (a->running && a->pending < 0)
            pthread_cond_wait(&a->cond, &a->mtx);
        if (!a->running) break;
        int id = a->pending;
        long deadline = a->pending_deadline;
        unsigned seq = a->cancel_seq;
        a->pending = -1;
        pthread_mutex_unlock(&a->mtx);

        do_play(a, (sound_id_t)id, deadline, seq);

        pthread_mutex_lock(&a->mtx);
    }
    pthread_mutex_unlock(&a->mtx);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* API                                                                */
/* ------------------------------------------------------------------ */

audio_t *audio_init(const char *sounds_dir, bool enabled) {
    audio_t *a = calloc(1, sizeof *a);
    if (!a) return NULL;
    a->enabled = enabled;
    a->pending = -1;
    a->pending_deadline = -1;
    a->dir = sounds_dir ? path_expand_tilde(sounds_dir) : NULL;

    if (enabled) {
        ao_initialize();
        a->driver_id = ao_default_driver_id();
        if (a->driver_id < 0) {
            log_warn(_("audio: no default libao driver; sound disabled"));
            a->enabled = false;
        } else {
            a->ok = true;
        }
    }

    pthread_mutex_init(&a->mtx, NULL);
    pthread_cond_init(&a->cond, NULL);
    a->running = true;
    if (pthread_create(&a->thread, NULL, audio_thread, a) != 0) {
        a->running = false;
        log_warn(_("audio: could not start playback thread"));
    }
    return a;
}

static void enqueue(audio_t *a, sound_id_t id, long deadline_ms) {
    if (!a || !a->enabled || !a->ok || !a->running) return;
    pthread_mutex_lock(&a->mtx);
    a->pending = (int)id;
    a->pending_deadline = deadline_ms;
    pthread_cond_signal(&a->cond);
    pthread_mutex_unlock(&a->mtx);
}

void audio_play(audio_t *a, sound_id_t id) {
    enqueue(a, id, -1);
}

void audio_prepare(audio_t *a, sound_id_t id, long deadline_ms) {
    enqueue(a, id, deadline_ms < 0 ? 0 : deadline_ms);
}

void audio_cancel(audio_t *a) {
    if (!a || !a->running) return;
    pthread_mutex_lock(&a->mtx);
    if (a->pending >= 0 && a->pending_deadline >= 0)
        a->pending = -1;            /* not picked up yet */
    a->cancel_seq++;                /* aborts one in progress */
    pthread_cond_broadcast(&a->cond);
    pthread_mutex_unlock(&a->mtx);
}

void audio_shutdown(audio_t *a) {
    if (!a) return;
    if (a->running) {
        pthread_mutex_lock(&a->mtx);
        a->running = false;
        pthread_cond_broadcast(&a->cond);
        pthread_mutex_unlock(&a->mtx);
        pthread_join(a->thread, NULL);
    }
    pthread_mutex_destroy(&a->mtx);
    pthread_cond_destroy(&a->cond);
    if (a->ok) ao_shutdown();
    free(a->dir);
    free(a);
}
