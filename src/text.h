#ifndef OVERLAY_TIMER_TEXT_H
#define OVERLAY_TIMER_TEXT_H

#include <stdbool.h>
#include <stddef.h>

/*
 * --text support: the argument is either a text file (one line per pomodoro)
 * or a literal string.
 */

/* Simple heuristic: no NUL bytes and valid UTF-8. */
bool text_is_text(const char *buf, size_t len);

/* Resolves `arg` into a list of lines. If `arg` names an existing regular file
 * that looks like text, returns its lines (CR stripped, trailing newline
 * ignored) and *is_file = true; otherwise returns `arg` itself as a single
 * line and *is_file = false. Lines are allocated; free with text_free(). */
void text_load(const char *arg, char ***lines, int *n, bool *is_file);

/* Splits `buf` into lines (same rules as for files). */
void text_split(const char *buf, size_t len, char ***lines, int *n);

void text_free(char **lines, int n);

/* Escapes a string for IPC (\ -> \\, newline -> \n). Allocated result. */
char *text_escape_str(const char *s);
/* Inverse of text_escape_str(). Allocated result. */
char *text_unescape_str(const char *s);

/* Serializes lines into one line for IPC (lines joined by an escaped newline).
 * Returns an allocated string. */
char *text_escape(char *const *lines, int n);

/* Inverse of text_escape(). An empty string gives zero lines. */
void text_unescape(const char *s, char ***lines, int *n);

/* ------------------------- Text shown by the daemon ------------------------- */

typedef struct {
    bool   has_file;      /* lines came from a file */
    char **lines;         /* file lines: line i goes with pomodoro i+1 */
    int    n_lines;
    char  *all;           /* string for every pomodoro (no file) */
    char  *override;      /* string over the file for a single pomodoro */
    int    override_pomo; /* pomodoro the override belongs to */
} text_state_t;

void text_state_clear(text_state_t *st);

/* Text from a file: replaces everything (string and override included).
 * Copies the lines. */
void text_state_set_file(text_state_t *st, char *const *lines, int n);

/* Text from a string. In a countdown, or in a pomodoro session without a
 * file, it replaces everything and applies to every pomodoro (returns 0).
 * With a file in a pomodoro session it overrides only the current pomodoro,
 * or the next one when `in_break` is true, and returns that pomodoro. */
int text_state_set_string(text_state_t *st, const char *s, bool pomodoro,
                          int pomo_index, bool in_break);

/* Line to show now (NULL = none). In pomodoro mode `pomo_index` is the
 * current pomodoro (during a break, the one that ended); an override whose
 * pomodoro has passed is discarded. */
const char *text_state_current(text_state_t *st, bool pomodoro, int pomo_index);

/* Builds the label shown on the overlay into buf. `base` is the pomodoro
 * label ("2/4", "break 2/4") or "" for a countdown. `line` is the text for
 * the current pomodoro/countdown (may be NULL or empty). */
void text_compose_label(const char *base, const char *line,
                        char *buf, size_t bufsz);

#endif /* OVERLAY_TIMER_TEXT_H */
