/* Tests for the command-line parser (src/cli.c) and the IPC serialization. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/cli.h"
#include "../src/config.h"

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", #cond, __LINE__); failures++; } \
} while (0)

/* Prepares opts with the default config and parses a literal argv. */
#define PARSE(...) \
    do { \
        char *argv[] = { "overlay-timer", ##__VA_ARGS__, NULL }; \
        int argc = (int)(sizeof(argv) / sizeof(argv[0])) - 1; \
        memset(&opts, 0, sizeof opts); \
        config_set_defaults(&opts.cfg); \
        ok = cli_parse(argc, argv, &opts); \
    } while (0)

static void test_countdown(void) {
    cli_opts_t opts; bool ok;
    PARSE("-t", "25:00");
    CHECK(ok);
    CHECK(opts.action == ACTION_START_TIMER);
    CHECK(opts.time_seconds == 1500);
    cli_free(&opts);
}

static void test_pomodoro(void) {
    cli_opts_t opts; bool ok;
    PARSE("--pomodoro", "4");
    CHECK(ok);
    CHECK(opts.action == ACTION_START_POMODORO);
    CHECK(opts.pomodoro_count == 4);
    cli_free(&opts);

    PARSE("--pomodoro", "0");
    CHECK(!ok); /* invalid count */
    cli_free(&opts);

    PARSE("--pomodoro", "4", "--sync");
    CHECK(ok && opts.action == ACTION_START_POMODORO && opts.sync);
    cli_free(&opts);

    PARSE("--sync", "--pomodoro", "2");
    CHECK(ok && opts.sync && opts.pomodoro_count == 2);
    cli_free(&opts);

    PARSE("-t", "10:00", "--sync");
    CHECK(!ok); /* --sync requires --pomodoro */
    cli_free(&opts);

    PARSE("--sync");
    CHECK(!ok);
    cli_free(&opts);
}

static void test_control(void) {
    cli_opts_t opts; bool ok;
    PARSE("--pause");
    CHECK(ok && opts.action == ACTION_PAUSE);
    cli_free(&opts);

    PARSE("--resume");
    CHECK(ok && opts.action == ACTION_RESUME);
    cli_free(&opts);

    PARSE("--stop");
    CHECK(ok && opts.action == ACTION_STOP);
    cli_free(&opts);
}

static void test_help_version(void) {
    cli_opts_t opts; bool ok;
    PARSE("--help");
    CHECK(ok && opts.action == ACTION_HELP);
    cli_free(&opts);

    PARSE("-V");
    CHECK(ok && opts.action == ACTION_VERSION);
    cli_free(&opts);
}

static void test_appearance_overrides(void) {
    cli_opts_t opts; bool ok;
    PARSE("-c", "green", "--alpha", "80", "--size", "15", "--corner", "tl");
    CHECK(ok);
    /* No primary action, but with overrides => RECONFIGURE. */
    CHECK(opts.action == ACTION_RECONFIGURE);
    CHECK(strcmp(opts.cfg.color, "green") == 0);
    CHECK(opts.cfg.alpha == 80);
    CHECK(opts.cfg.size == 15);
    CHECK(opts.cfg.corner == CORNER_TL);
    CHECK(opts.set.color && opts.set.alpha && opts.set.size && opts.set.corner);
    CHECK(!opts.set.font); /* not set */
    cli_free(&opts);
}

static void test_invalid_values(void) {
    cli_opts_t opts; bool ok;
    PARSE("--alpha", "200"); CHECK(!ok); cli_free(&opts);
    PARSE("--size", "-5");   CHECK(!ok); cli_free(&opts);
    PARSE("--corner", "xx"); CHECK(!ok); cli_free(&opts);
    PARSE("-t", "99:99");    CHECK(!ok); cli_free(&opts);
    PARSE("--format", "zzz");CHECK(!ok); cli_free(&opts);
}

static void test_backend_flags(void) {
    cli_opts_t opts; bool ok;
    PARSE("--wayland");
    CHECK(ok && opts.cfg.backend == BACKEND_WAYLAND && opts.set.backend);
    cli_free(&opts);

    PARSE("--x11");
    CHECK(ok && opts.cfg.backend == BACKEND_X11 && opts.set.backend);
    cli_free(&opts);
}

static void test_sound_flags(void) {
    cli_opts_t opts; bool ok;
    PARSE("--no-sound");
    CHECK(ok && opts.cfg.enable_sound == false && opts.set.enable_sound);
    cli_free(&opts);

    PARSE("--sound");
    CHECK(ok && opts.cfg.enable_sound == true && opts.set.enable_sound);
    cli_free(&opts);
}

static void test_none_action(void) {
    cli_opts_t opts; bool ok;
    PARSE();
    CHECK(ok && opts.action == ACTION_NONE);
    cli_free(&opts);
}

static void test_set_message(void) {
    cli_opts_t opts; bool ok;
    PARSE("-c", "#00ff00", "--corner", "br", "--alpha", "50");
    CHECK(ok);
    char buf[1024];
    int n = cli_build_set_message(&opts, buf, sizeof buf);
    CHECK(n == 3);
    CHECK(strncmp(buf, "SET", 3) == 0);
    CHECK(strstr(buf, "color=#00ff00") != NULL);
    CHECK(strstr(buf, "corner=br") != NULL);
    CHECK(strstr(buf, "alpha=50") != NULL);
    cli_free(&opts);

    /* screen becomes a comma-separated list. */
    PARSE("--screen", "0,1,2");
    CHECK(ok);
    n = cli_build_set_message(&opts, buf, sizeof buf);
    CHECK(n == 1);
    CHECK(strstr(buf, "screen=0,1,2") != NULL);
    cli_free(&opts);
}

static void test_text(void) {
    cli_opts_t opts; bool ok;
    PARSE("--text", "hello world", "--pomodoro", "3");
    CHECK(ok && opts.action == ACTION_START_POMODORO);
    CHECK(opts.n_text_lines == 1 && strcmp(opts.text_lines[0], "hello world") == 0);
    cli_free(&opts);

    /* Alone: changes the running timer. */
    PARSE("--text", "x");
    CHECK(ok && opts.action == ACTION_RECONFIGURE && opts.set.text);
    char *m = cli_build_text_message(&opts);
    CHECK(strcmp(m, "TEXT STR x") == 0);
    free(m);
    char buf[256];
    CHECK(cli_build_set_message(&opts, buf, sizeof buf) == 0);
    cli_free(&opts);

    PARSE("--no-text");
    CHECK(ok && opts.action == ACTION_RECONFIGURE && opts.n_text_lines == 0);
    m = cli_build_text_message(&opts);
    CHECK(strcmp(m, "TEXT") == 0);
    free(m);
    cli_free(&opts);

    /* The last one wins. */
    PARSE("--text", "a", "--no-text");
    CHECK(ok && opts.n_text_lines == 0);
    cli_free(&opts);
    PARSE("--no-text", "--text", "a");
    CHECK(ok && opts.n_text_lines == 1);
    cli_free(&opts);

    /* An empty string is a string (hides the text), not --no-text. */
    PARSE("--text", "");
    m = cli_build_text_message(&opts);
    CHECK(strcmp(m, "TEXT STR ") == 0);
    free(m);
    cli_free(&opts);

    /* A file sends its lines. */
    FILE *fp = fopen("test_cli_text.txt", "wb");
    fputs("a b\nc\n", fp);
    fclose(fp);
    PARSE("--text", "test_cli_text.txt");
    CHECK(ok && opts.text_is_file && opts.n_text_lines == 2);
    m = cli_build_text_message(&opts);
    CHECK(strcmp(m, "TEXT FILE a b\\nc") == 0);
    free(m);
    cli_free(&opts);
    remove("test_cli_text.txt");
}

int main(void) {
    test_countdown();
    test_pomodoro();
    test_control();
    test_help_version();
    test_appearance_overrides();
    test_invalid_values();
    test_backend_flags();
    test_sound_flags();
    test_none_action();
    test_set_message();
    test_text();
    if (failures == 0) { printf("all cli tests passed\n"); return 0; }
    printf("%d cli test(s) failed\n", failures);
    return 1;
}
