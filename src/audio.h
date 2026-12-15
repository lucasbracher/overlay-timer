#ifndef OVERLAY_TIMER_AUDIO_H
#define OVERLAY_TIMER_AUDIO_H

#include <stdbool.h>

/*
 * Audio via libao + libsndfile.
 *
 * Plays .wav files from a configurable folder. If the file does not exist,
 * generates a synthesized triangular tone (long or short).
 *
 * Playback happens in its own thread so as not to block the daemon loop.
 *
 * Output devices (Bluetooth headphones especially) sleep when idle and take
 * a few hundred ms to wake up, swallowing the start of a short sound. To have
 * the sound come out exactly when the overlay changes, the daemon calls
 * audio_prepare() about a second before the event: the device is opened
 * right away and fed silence until the deadline, and the sound follows in
 * the same stream, timed by counting samples.
 */

typedef enum {
    SOUND_TIMER_END = 0,   /* end of the countdown or of the last pomodoro (long) */
    SOUND_POMODORO_END,    /* end of a work block (short) */
    SOUND_BREAK_END        /* end of a break (short) */
} sound_id_t;

typedef struct audio audio_t;

/* Initializes the audio subsystem.
 *   sounds_dir : folder with timer_end.wav / pomodoro_end.wav / break_end.wav
 *                (may contain '~'); may be NULL to use only the fallback.
 *   enabled    : if false, all play calls become no-ops.
 * Returns NULL on libao initialization failure. */
audio_t *audio_init(const char *sounds_dir, bool enabled);

/* Plays the identified sound now (asynchronous), with a silent lead-in so a
 * sleeping device has time to wake up. Fallback for when the event was not
 * prepared ahead of time. */
void audio_play(audio_t *a, sound_id_t id);

/* Opens the device now and plays the sound at `deadline_ms`, a
 * CLOCK_MONOTONIC time in milliseconds, feeding silence until then.
 * Asynchronous. */
void audio_prepare(audio_t *a, sound_id_t id, long deadline_ms);

/* Cancels a prepared sound that has not started yet (e.g. the timer was
 * paused right before the event). */
void audio_cancel(audio_t *a);

/* Shuts down, waiting for the current sound to finish (up to a short limit). */
void audio_shutdown(audio_t *a);

#endif /* OVERLAY_TIMER_AUDIO_H */
