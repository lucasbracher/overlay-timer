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
 * ignored); otherwise returns `arg` itself as a single line. Lines are
 * allocated; free with text_free(). */
void text_load(const char *arg, char ***lines, int *n);

/* Splits `buf` into lines (same rules as for files). */
void text_split(const char *buf, size_t len, char ***lines, int *n);

void text_free(char **lines, int n);

/* Serializes lines into one line for IPC (\ -> \\, newline -> \n).
 * Returns an allocated string. */
char *text_escape(char *const *lines, int n);

/* Inverse of text_escape(). An empty string gives zero lines. */
void text_unescape(const char *s, char ***lines, int *n);

/* Builds the label shown on the overlay into buf. `base` is the pomodoro
 * label ("2/4", "break 2/4") or "" for a countdown. `line` is the text for
 * the current pomodoro/countdown (may be NULL or empty). */
void text_compose_label(const char *base, const char *line,
                        char *buf, size_t bufsz);

#endif /* OVERLAY_TIMER_TEXT_H */
