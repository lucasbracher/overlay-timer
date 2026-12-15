#include "daemon.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "backend.h"
#include "config.h"
#include "i18n.h"
#include "ipc.h"
#include "text.h"
#include "timer.h"
#include "util.h"
#include "audio.h"

#ifdef _WIN32
/* Winsock: the IPC socket is a SOCKET, polled with WSAPoll (which ignores
 * entries with a negative fd, like poll). */
#include <winsock2.h>
#define poll(f, n, t) WSAPoll((f), (n), (t))
#else
#include <poll.h>
#endif

typedef struct {
    config_t cfg;
    otimer_t  timer;
    audio_t  *audio;
    overlay_backend_t *backend;
    text_state_t text;    /* --text */
    int armed;            /* sound_id_t prepared for the next tick, or -1 */
    volatile sig_atomic_t stop_requested;
} daemon_state_t;

static daemon_state_t *g_state = NULL;
static volatile sig_atomic_t g_signal = 0;

static void on_signal(int sig) {
    g_signal = sig;
    if (g_state) g_state->stop_requested = 1;
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Cor conforme a fase atual. */
static void pick_color(daemon_state_t *st, rgb_t *out) {
    const char *name;
    if (st->timer.kind == TIMER_POMODORO)
        name = timer_in_break(&st->timer) ? st->cfg.break_color
                                          : st->cfg.pomodoro_color;
    else
        name = st->cfg.color;
    if (!parse_color(name, out)) { out->r = 255; out->g = 0; out->b = 0; }
}

static void build_frame(daemon_state_t *st, overlay_frame_t *f, bool visible) {
    static char textbuf[16];
    static char labelbuf[512];
    char base[64];
    timer_text(&st->timer, textbuf, sizeof textbuf);
    timer_label(&st->timer, base, sizeof base);

    const char *line = text_state_current(&st->text,
                                          st->timer.kind == TIMER_POMODORO,
                                          st->timer.pomo_index);
    text_compose_label(base, line, labelbuf, sizeof labelbuf);

    rgb_t c;
    pick_color(st, &c);

    f->text = textbuf;
    f->label = labelbuf[0] ? labelbuf : NULL;
    f->color = c;
    f->alpha = st->cfg.alpha;
    f->size = st->cfg.size;
    f->font = st->cfg.font;
    f->corner = st->cfg.corner;
    f->visible = visible;
}

static void handle_set(daemon_state_t *st, char *args, char *resp, size_t rsz) {
    int applied = 0, failed = 0;
    bool screens_changed = false, backend_rejected = false;
    char *save = NULL;
    for (char *tok = str_tok(args, " \t", &save); tok;
         tok = str_tok(NULL, " \t", &save)) {
        char *eq = strchr(tok, '=');
        if (!eq) { failed++; continue; }
        *eq = '\0';
        /* The window system cannot be switched under a running overlay. */
        if (str_ieq(tok, "backend")) { backend_rejected = true; failed++; continue; }
        if (config_set_kv(&st->cfg, tok, eq + 1)) {
            applied++;
            if (str_ieq(tok, "screen")) screens_changed = true;
        } else {
            failed++;
        }
    }

    /* Rebuild the overlays on the new screens right away. */
    char screens_msg[256] = "";
    if (screens_changed && st->backend)
        backend_set_screens(st->backend, st->cfg.screens, st->cfg.n_screens,
                            screens_msg, sizeof screens_msg);

    size_t off;
    if (failed) off = (size_t)snprintf(resp, rsz, "ERR %d applied, %d invalid", applied, failed);
    else        off = (size_t)snprintf(resp, rsz, "OK %d applied", applied);
    if (backend_rejected && off < rsz)
        off += (size_t)snprintf(resp + off, rsz - off, "; %s",
                                _("backend cannot be changed while running"));
    if (screens_msg[0] && off < rsz)
        snprintf(resp + off, rsz - off, "; %s", screens_msg);
    log_info(_("reconfigure: %d applied, %d invalid"), applied, failed);
}

/* "TEXT FILE <lines>", "TEXT STR <string>" or "TEXT" (clear). */
static void handle_text(daemon_state_t *st, const char *args, char *resp, size_t rsz) {
    /* The payload starts after exactly one space (it may begin with spaces). */
    const char *payload = strchr(args, ' ');
    payload = payload ? payload + 1 : "";
    size_t kind_len = strcspn(args, " ");

    if (!*args) {
        text_state_clear(&st->text);
        snprintf(resp, rsz, "OK text cleared");
        log_info(_("text cleared"));
    } else if (kind_len == 4 && strncmp(args, "FILE", 4) == 0) {
        char **lines; int n;
        text_unescape(payload, &lines, &n);
        text_state_set_file(&st->text, lines, n);
        text_free(lines, n);
        snprintf(resp, rsz, "OK text file set (%d lines)", n);
        log_info(_("text: file with %d line(s)"), n);
    } else if (kind_len == 3 && strncmp(args, "STR", 3) == 0) {
        char *s = text_unescape_str(payload);
        int pomo = text_state_set_string(&st->text, s,
                                         st->timer.kind == TIMER_POMODORO,
                                         st->timer.pomo_index,
                                         timer_in_break(&st->timer));
        free(s);
        if (pomo) snprintf(resp, rsz, "OK text set for pomodoro %d only", pomo);
        else      snprintf(resp, rsz, "OK text set for all pomodoros");
        if (pomo) log_info(_("text: override for pomodoro %d"), pomo);
        else      log_info(_("text: string for all pomodoros"));
    } else {
        snprintf(resp, rsz, "ERR invalid TEXT command");
    }
}

static bool handle_command(daemon_state_t *st, char *line, char *resp, size_t rsz) {
    resp[0] = '\0';

    char *sp = line;
    while (*sp && *sp != ' ') sp++;
    char verb[32];
    size_t vlen = (size_t)(sp - line);
    if (vlen >= sizeof verb) vlen = sizeof verb - 1;
    memcpy(verb, line, vlen);
    verb[vlen] = '\0';
    while (*sp == ' ') sp++;
    char *args = sp;

    if (str_ieq(verb, "PAUSE"))  { timer_pause(&st->timer);  snprintf(resp, rsz, "OK paused");  log_info(_("paused"));  return false; }
    if (str_ieq(verb, "RESUME")) { timer_resume(&st->timer); snprintf(resp, rsz, "OK resumed"); log_info(_("resumed")); return false; }
    if (str_ieq(verb, "STOP"))   { snprintf(resp, rsz, "OK stopping"); log_info(_("stop requested via IPC")); return true; }
    if (str_ieq(verb, "STATUS")) {
        char buf[16];
        timer_text(&st->timer, buf, sizeof buf);
        snprintf(resp, rsz, "OK %s %s", buf,
                 timer_is_paused(&st->timer) ? "paused" : "running");
        return false;
    }
    if (str_ieq(verb, "SET")) { handle_set(st, args, resp, rsz); return false; }
    if (str_ieq(verb, "TEXT")) { handle_text(st, args, resp, rsz); return false; }

    snprintf(resp, rsz, "ERR unknown command: %s", verb);
    return false;
}

static sound_id_t sound_for_event(timer_event_t ev) {
    switch (ev) {
        case TEVENT_POMODORO_END: return SOUND_POMODORO_END;
        case TEVENT_BREAK_END:    return SOUND_BREAK_END;
        default:                  return SOUND_TIMER_END;
    }
}

/* Keeps the audio prepared for the event of the next tick: when that tick
 * will end the phase (1 s left, running), the device is opened now and the
 * sound is scheduled for `next_tick`, so it comes out together with the
 * overlay change instead of after the device wakes up. Cancels it if the
 * timer was paused meanwhile. */
static void update_prepared_sound(daemon_state_t *st, long next_tick) {
    int want = -1;
    if (!timer_is_paused(&st->timer) && !timer_is_finished(&st->timer) &&
        st->timer.remaining == 1) {
        timer_event_t ev = timer_next_event(&st->timer);
        if (ev != TEVENT_NONE) want = (int)sound_for_event(ev);
    }
    if (want == st->armed) return;
    if (st->armed >= 0) audio_cancel(st->audio);
    if (want >= 0) audio_prepare(st->audio, (sound_id_t)want, next_tick);
    st->armed = want;
}

/* Sound for an event that just happened: already scheduled if it was
 * prepared, otherwise played now. */
static void play_event_sound(daemon_state_t *st, timer_event_t ev) {
    sound_id_t id = sound_for_event(ev);
    if (st->armed == (int)id) {
        st->armed = -1;
        return;
    }
    if (st->armed >= 0) audio_cancel(st->audio);
    st->armed = -1;
    audio_play(st->audio, id);
}

#define BLINK_PERIOD_MS 350
#define BLINK_DURATION_MS 4000

int daemon_run(const cli_opts_t *opts) {
    daemon_state_t st;
    memset(&st, 0, sizeof st);
    st.armed = -1;
    config_copy(&st.cfg, &opts->cfg);
    g_state = &st;
    if (opts->text_is_file)
        text_state_set_file(&st.text, opts->text_lines, opts->n_text_lines);
    else if (opts->n_text_lines > 0)
        text_state_set_string(&st.text, opts->text_lines[0], false, 0, false);

    if (opts->action == ACTION_START_POMODORO) {
        timer_init_pomodoro(&st.timer, opts->pomodoro_count, &st.cfg);
        log_info(_("daemon: starting %d pomodoro(s)"), opts->pomodoro_count);
    } else {
        timer_init_countdown(&st.timer, opts->time_seconds, st.cfg.format);
        log_info(_("daemon: starting countdown of %ld s"), opts->time_seconds);
    }

    ipc_server_t srv;
    if (ipc_server_start(&srv) != 0) {
        log_error(_("daemon: could not start IPC server"));
        config_free(&st.cfg);
        return 1;
    }

    char *berr = NULL;
    overlay_backend_t *backend = backend_create(st.cfg.backend, &st.cfg, &berr);
    if (!backend) {
        log_error(_("daemon: backend init failed: %s"), berr ? berr : "?");
        free(berr);
        ipc_server_stop(&srv);
        config_free(&st.cfg);
        return 1;
    }
    st.backend = backend;
    log_info(_("daemon: backend '%s' ready"), backend_name(backend));

    st.audio = audio_init(st.cfg.sounds_dir, st.cfg.enable_sound);

#ifdef _WIN32
    /* No sigaction/SIGPIPE; the daemon is normally stopped via IPC anyway. */
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
#else
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
#endif

    /* --sync: align with the wall clock right before the first frame, so
     * backend startup time does not skew it. The first tick lands on the next
     * wall-clock second boundary. */
    long first_tick_ms = 1000;
    if (opts->sync && st.timer.kind == TIMER_POMODORO) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        time_t now = ts.tv_sec;
        struct tm lt;
        local_time(&now, &lt);
        long since_midnight = lt.tm_hour * 3600L + lt.tm_min * 60L + lt.tm_sec;
        timer_sync_pomodoro(&st.timer,
                            timer_cycle_offset(since_midnight,
                                               st.timer.pomo_seconds,
                                               st.timer.break_seconds));
        first_tick_ms = 1000 - ts.tv_nsec / 1000000L;
        log_info(_("daemon: synced with clock (%ld s left in %s)"),
                 st.timer.remaining,
                 timer_in_break(&st.timer) ? "break" : "pomodoro");
    }

    overlay_frame_t frame;
    build_frame(&st, &frame, true);
    backend_render(backend, &frame);

    int backend_fd = backend_get_fd(backend);
    long next_tick = now_ms() + first_tick_ms;
    update_prepared_sound(&st, next_tick);

    bool finished = false;
    bool blink_on = true;
    long blink_toggle_at = 0;
    long blink_end_at = 0;
    int exit_code = 0;

    while (!st.stop_requested) {
        long now = now_ms();
        long timeout = next_tick - now;
        if (finished) {
            long bt = blink_toggle_at - now;
            if (bt < timeout) timeout = bt;
        }
        if (timeout < 0) timeout = 0;

        struct pollfd pfds[2];
        pfds[0].fd = srv.listen_fd; pfds[0].events = POLLIN; pfds[0].revents = 0;
        pfds[1].fd = backend_fd;    pfds[1].events = POLLIN; pfds[1].revents = 0;

        /* Only poll the backend slot when it has an fd (WSAPoll on Windows
         * does not reliably ignore an invalid entry). */
        int pr = poll(pfds, backend_fd >= 0 ? 2 : 1, (int)timeout);
        if (pr < 0) {
            if (errno == EINTR) continue;
            log_error(_("poll failed: %s"), strerror(errno));
            exit_code = 1;
            break;
        }

        /* Backends without a pollable fd (macOS, Win32) are pumped every iteration. */
        if (backend_fd < 0 || (pfds[1].revents & POLLIN))
            backend_pump_events(backend);
        /* Debounced overlay rebuild after a monitor connect/disconnect. */
        backend_tick(backend);

        if (pfds[0].revents & POLLIN) {
            static char line[IPC_MAX_LINE];
            char resp[1024];
            int cfd = ipc_server_accept(&srv, line, sizeof line);
            if (cfd >= 0) {
                bool should_stop = handle_command(&st, line, resp, sizeof resp);
                ipc_server_reply(cfd, resp);
                if (!finished) update_prepared_sound(&st, next_tick);
                if (!finished) {
                    build_frame(&st, &frame, true);
                    backend_render(backend, &frame);
                }
                if (should_stop) break;
            }
        }

        now = now_ms();

        if (!finished && now >= next_tick) {
            next_tick += 1000;
            timer_event_t ev = timer_tick(&st.timer);

            build_frame(&st, &frame, true);
            backend_render(backend, &frame);

            switch (ev) {
            case TEVENT_POMODORO_END:
                log_info(_("pomodoro ended -> break"));
                play_event_sound(&st, TEVENT_POMODORO_END);
                break;
            case TEVENT_BREAK_END:
                log_info(_("break ended -> pomodoro"));
                play_event_sound(&st, TEVENT_BREAK_END);
                break;
            case TEVENT_FINISHED:
                log_info(_("timer finished"));
                play_event_sound(&st, TEVENT_FINISHED);
                finished = true;
                blink_on = false;
                blink_toggle_at = now + BLINK_PERIOD_MS;
                blink_end_at = now + BLINK_DURATION_MS;
                break;
            case TEVENT_NONE:
            default:
                break;
            }
            if (!finished) update_prepared_sound(&st, next_tick);
        }

        if (finished) {
            if (now >= blink_end_at) break;
            if (now >= blink_toggle_at) {
                blink_toggle_at = now + BLINK_PERIOD_MS;
                blink_on = !blink_on;
                build_frame(&st, &frame, blink_on);
                backend_render(backend, &frame);
            }
        }
    }

    if (g_signal)
        log_info(_("daemon: received signal %d, shutting down"), (int)g_signal);

    audio_shutdown(st.audio);
    st.backend = NULL;
    backend_destroy(backend);
    ipc_server_stop(&srv);
    config_free(&st.cfg);
    text_state_clear(&st.text);
    g_state = NULL;
    return exit_code;
}
