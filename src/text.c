#include "text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "util.h"

/* Only the beginning of huge files is read. */
#define TEXT_MAX_FILE (1024 * 1024)

/* Length of a valid UTF-8 sequence starting at s (0 if invalid). */
static size_t utf8_seq_len(const unsigned char *s, size_t avail) {
    unsigned char c = s[0];
    size_t n;
    if (c < 0x80) return 1;
    else if (c >= 0xC2 && c <= 0xDF) n = 2;
    else if (c >= 0xE0 && c <= 0xEF) n = 3;
    else if (c >= 0xF0 && c <= 0xF4) n = 4;
    else return 0;
    if (avail < n) return 0;
    for (size_t i = 1; i < n; i++)
        if ((s[i] & 0xC0) != 0x80) return 0;
    /* Overlongs, surrogates and > U+10FFFF. */
    if (c == 0xE0 && s[1] < 0xA0) return 0;
    if (c == 0xED && s[1] > 0x9F) return 0;
    if (c == 0xF0 && s[1] < 0x90) return 0;
    if (c == 0xF4 && s[1] > 0x8F) return 0;
    return n;
}

bool text_is_text(const char *buf, size_t len) {
    const unsigned char *s = (const unsigned char *)buf;
    size_t i = 0;
    while (i < len) {
        if (s[i] == '\0') return false;
        size_t n = utf8_seq_len(s + i, len - i);
        if (n == 0) return false;
        i += n;
    }
    return true;
}

static void push_line(char ***lines, int *n, const char *s, size_t len) {
    if (len > 0 && s[len - 1] == '\r') len--;
    char *l = xmalloc(len + 1);
    memcpy(l, s, len);
    l[len] = '\0';
    *lines = xrealloc(*lines, sizeof(char *) * (size_t)(*n + 1));
    (*lines)[(*n)++] = l;
}

void text_split(const char *buf, size_t len, char ***lines, int *n) {
    *lines = NULL;
    *n = 0;
    size_t start = 0;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\n') {
            push_line(lines, n, buf + start, i - start);
            start = i + 1;
        }
    }
    if (start < len) push_line(lines, n, buf + start, len - start);
}

/* Reads a regular file; returns NULL if it cannot be read. */
static char *read_file(const char *path, size_t *len) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    char *buf = xmalloc(TEXT_MAX_FILE + 1);
    size_t r = fread(buf, 1, TEXT_MAX_FILE, fp);
    bool truncated = r == TEXT_MAX_FILE && fgetc(fp) != EOF;
    bool err = ferror(fp);
    fclose(fp);
    if (err) { free(buf); return NULL; }
    /* Do not cut a line (or a UTF-8 character) in half. */
    if (truncated)
        while (r > 0 && buf[r - 1] != '\n') r--;
    buf[r] = '\0';
    *len = r;
    return buf;
}

void text_load(const char *arg, char ***lines, int *n, bool *is_file) {
    size_t len = 0;
    char *buf = read_file(arg, &len);
    if (buf && text_is_text(buf, len)) {
        text_split(buf, len, lines, n);
        free(buf);
        *is_file = true;
        return;
    }
    free(buf);
    *is_file = false;
    *lines = xmalloc(sizeof(char *));
    (*lines)[0] = xstrdup(arg);
    *n = 1;
}

void text_free(char **lines, int n) {
    for (int i = 0; i < n; i++) free(lines[i]);
    free(lines);
}

/* Appends the escaped form of s at p; returns the new end. */
static char *escape_into(char *p, const char *s) {
    for (; *s; s++) {
        if (*s == '\\')      { *p++ = '\\'; *p++ = '\\'; }
        else if (*s == '\n') { *p++ = '\\'; *p++ = 'n'; }
        else                 *p++ = *s;
    }
    return p;
}

char *text_escape_str(const char *s) {
    char *out = xmalloc(2 * strlen(s) + 1);
    *escape_into(out, s) = '\0';
    return out;
}

char *text_unescape_str(const char *s) {
    char *buf = xmalloc(strlen(s) + 1), *p = buf;
    for (; *s; s++) {
        if (*s == '\\' && s[1]) {
            s++;
            *p++ = (*s == 'n') ? '\n' : *s;
        } else {
            *p++ = *s;
        }
    }
    *p = '\0';
    return buf;
}

char *text_escape(char *const *lines, int n) {
    size_t sz = 1;
    for (int i = 0; i < n; i++) sz += 2 * strlen(lines[i]) + 2;
    char *out = xmalloc(sz), *p = out;
    for (int i = 0; i < n; i++) {
        if (i) { *p++ = '\\'; *p++ = 'n'; }
        p = escape_into(p, lines[i]);
    }
    *p = '\0';
    return out;
}

void text_unescape(const char *s, char ***lines, int *n) {
    char *buf = text_unescape_str(s);
    char *p = buf + strlen(buf);
    /* Escaped input has no trailing newline to ignore, so empty final
     * lines must be kept: split by hand. */
    *lines = NULL;
    *n = 0;
    if (p == buf) { free(buf); return; }
    char *start = buf;
    for (char *q = buf;; q++) {
        if (*q == '\n' || *q == '\0') {
            push_line(lines, n, start, (size_t)(q - start));
            if (*q == '\0') break;
            start = q + 1;
        }
    }
    free(buf);
}

void text_compose_label(const char *base, const char *line,
                        char *buf, size_t bufsz) {
    if (!bufsz) return;
    bool has_line = line && *line;
    if (has_line && base && *base)
        snprintf(buf, bufsz, "%s \xC2\xB7 %s", base, line); /* "·" */
    else
        snprintf(buf, bufsz, "%s", has_line ? line : (base ? base : ""));

    /* If snprintf truncated in the middle of a UTF-8 character, drop it. */
    size_t len = strlen(buf);
    size_t i = len;
    while (i > 0 && (((unsigned char)buf[i - 1]) & 0xC0) == 0x80) i--;
    if (i > 0 && ((unsigned char)buf[i - 1]) >= 0xC0 &&
        utf8_seq_len((const unsigned char *)buf + i - 1, len - (i - 1)) == 0)
        buf[i - 1] = '\0';
}

/* ------------------------- Text shown by the daemon ------------------------- */

void text_state_clear(text_state_t *st) {
    text_free(st->lines, st->n_lines);
    free(st->all);
    free(st->override);
    memset(st, 0, sizeof *st);
}

void text_state_set_file(text_state_t *st, char *const *lines, int n) {
    text_state_clear(st);
    st->has_file = true;
    if (n > 0) st->lines = xmalloc(sizeof(char *) * (size_t)n);
    for (int i = 0; i < n; i++) st->lines[i] = xstrdup(lines[i]);
    st->n_lines = n;
}

int text_state_set_string(text_state_t *st, const char *s, bool pomodoro,
                          int pomo_index, bool in_break) {
    if (pomodoro && st->has_file) {
        free(st->override);
        st->override = xstrdup(s);
        st->override_pomo = in_break ? pomo_index + 1 : pomo_index;
        return st->override_pomo;
    }
    text_state_clear(st);
    st->all = xstrdup(s);
    return 0;
}

const char *text_state_current(text_state_t *st, bool pomodoro, int pomo_index) {
    if (!pomodoro) {
        if (st->has_file) return st->n_lines > 0 ? st->lines[0] : NULL;
        return st->all;
    }
    if (st->override) {
        if (pomo_index <= st->override_pomo) return st->override;
        free(st->override); /* its pomodoro is over */
        st->override = NULL;
    }
    if (st->has_file) {
        int idx = pomo_index - 1;
        return (idx >= 0 && idx < st->n_lines) ? st->lines[idx] : NULL;
    }
    return st->all;
}
