/* Tests for --text resolution, IPC escaping and label composition. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/text.h"

static int failures = 0;
#define CHECK(cond) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", #cond, __LINE__); failures++; } \
} while (0)

/* Test files are created in the current directory (portable: no mkdtemp on
 * Windows) and removed at the end. */
static const char *const TMP_FILES[] = {
    "test_text_a.txt", "test_text_nonl.txt", "test_text_empty.txt",
    "test_text_bin.dat"
};

static const char *write_tmp(const char *name, const char *data, size_t len) {
    FILE *fp = fopen(name, "wb");
    if (!fp) { printf("FAIL: cannot create %s\n", name); failures++; return name; }
    fwrite(data, 1, len, fp);
    fclose(fp);
    return name;
}

static void test_heuristic(void) {
    CHECK(text_is_text("hello\n", 6));
    CHECK(text_is_text("ol\xC3\xA1", 4));         /* "olá" */
    CHECK(text_is_text("", 0));
    CHECK(!text_is_text("a\0b", 3));               /* NUL */
    CHECK(!text_is_text("ol\xE1", 3));             /* Latin-1 */
    CHECK(!text_is_text("\xC3", 1));               /* truncated */
}

static void test_load(void) {
    char **l; int n; bool f;

    text_load("just a string", &l, &n, &f);
    CHECK(n == 1 && !f && strcmp(l[0], "just a string") == 0);
    text_free(l, n);

    text_load(".", &l, &n, &f); /* directory: literal */
    CHECK(n == 1 && strcmp(l[0], ".") == 0);
    text_free(l, n);

    text_load("test_text_does_not_exist.txt", &l, &n, &f);
    CHECK(n == 1 && strcmp(l[0], "test_text_does_not_exist.txt") == 0);
    text_free(l, n);

    const char *p = write_tmp("test_text_a.txt", "one\r\ntwo\n\nfour\n", 15);
    text_load(p, &l, &n, &f);
    CHECK(n == 4 && f);
    CHECK(n == 4 && strcmp(l[0], "one") == 0 && strcmp(l[1], "two") == 0 &&
          l[2][0] == '\0' && strcmp(l[3], "four") == 0);
    text_free(l, n);

    p = write_tmp("test_text_nonl.txt", "x\ny", 3);
    text_load(p, &l, &n, &f);
    CHECK(n == 2 && strcmp(l[1], "y") == 0);
    text_free(l, n);

    p = write_tmp("test_text_empty.txt", "", 0);
    text_load(p, &l, &n, &f);
    CHECK(n == 0 && f);
    text_free(l, n);

    p = write_tmp("test_text_bin.dat", "ab\0cd", 5);
    text_load(p, &l, &n, &f);
    CHECK(n == 1 && !f && strcmp(l[0], p) == 0);
    text_free(l, n);
}

static void test_escape(void) {
    char *in[] = { "a b", "c\\n", "", "d" };
    char *e = text_escape(in, 4);
    CHECK(strchr(e, '\n') == NULL);
    char **l; int n;
    text_unescape(e, &l, &n);
    CHECK(n == 4);
    for (int i = 0; i < n && i < 4; i++) CHECK(strcmp(l[i], in[i]) == 0);
    text_free(l, n);
    free(e);

    text_unescape("", &l, &n);
    CHECK(n == 0);
    text_free(l, n);

    /* A single string keeps embedded newlines and backslashes. */
    const char *str = " a\\b\nc ";
    e = text_escape_str(str);
    CHECK(strchr(e, '\n') == NULL);
    char *back = text_unescape_str(e);
    CHECK(strcmp(back, str) == 0);
    free(back);
    free(e);
}

static void test_compose(void) {
    char buf[64];
    text_compose_label("2/4", "write", buf, sizeof buf);
    CHECK(strcmp(buf, "2/4 \xC2\xB7 write") == 0);
    text_compose_label("2/4", NULL, buf, sizeof buf);
    CHECK(strcmp(buf, "2/4") == 0);
    text_compose_label("2/4", "", buf, sizeof buf);
    CHECK(strcmp(buf, "2/4") == 0);
    text_compose_label("", "hello", buf, sizeof buf);
    CHECK(strcmp(buf, "hello") == 0);
    text_compose_label("", NULL, buf, sizeof buf);
    CHECK(buf[0] == '\0');

    /* Truncation never leaves half a UTF-8 character. */
    char small[6];
    text_compose_label("", "ab\xC3\xA1\xC3\xA1", small, sizeof small); /* "abáá" */
    CHECK(strcmp(small, "ab\xC3\xA1") == 0);
    CHECK(text_is_text(small, strlen(small)));
}

#define CUR(pomo) text_state_current(&st, true, (pomo))
#define IS(v, str) ((v) && strcmp((v), (str)) == 0)

static void test_state(void) {
    text_state_t st = {0};
    char *file[] = { "one", "two", "three" };

    /* Nothing set. */
    CHECK(CUR(1) == NULL);
    CHECK(text_state_current(&st, false, 0) == NULL);

    /* A string goes with every pomodoro (and the --sync pomodoro 0). */
    CHECK(text_state_set_string(&st, "s", true, 2, false) == 0);
    CHECK(IS(CUR(0), "s") && IS(CUR(1), "s") && IS(CUR(4), "s"));
    /* Another string replaces it, still for every pomodoro. */
    CHECK(text_state_set_string(&st, "t", true, 3, false) == 0);
    CHECK(IS(CUR(1), "t") && IS(CUR(9), "t"));

    /* A file replaces the string: line i goes with pomodoro i. */
    text_state_set_file(&st, file, 3);
    CHECK(CUR(0) == NULL);
    CHECK(IS(CUR(1), "one") && IS(CUR(3), "three"));
    CHECK(CUR(4) == NULL); /* fewer lines than pomodoros */

    /* String over a file during pomodoro 2: only pomodoro 2 (and its break). */
    CHECK(text_state_set_string(&st, "o", true, 2, false) == 2);
    CHECK(IS(CUR(2), "o"));
    CHECK(IS(CUR(2), "o")); /* break after pomodoro 2 */
    CHECK(IS(CUR(3), "three")); /* expired */
    CHECK(st.override == NULL);

    /* During the break after pomodoro 2 it goes with pomodoro 3. */
    CHECK(text_state_set_string(&st, "p", true, 2, true) == 3);
    CHECK(IS(CUR(2), "p")); /* rest of the break */
    CHECK(IS(CUR(3), "p"));
    CHECK(CUR(4) == NULL); /* back to the file (no line 4) */

    /* A new override replaces the previous one. */
    CHECK(text_state_set_string(&st, "q", true, 1, false) == 1);
    CHECK(text_state_set_string(&st, "r", true, 1, false) == 1);
    CHECK(IS(CUR(1), "r"));

    /* A new file discards the override. */
    text_state_set_file(&st, file, 2);
    CHECK(IS(CUR(1), "one") && st.override == NULL);

    /* An empty override hides the text of that pomodoro only. */
    text_state_set_string(&st, "", true, 1, false);
    CHECK(IS(CUR(1), ""));
    CHECK(IS(CUR(2), "two"));

    /* Clear removes everything. */
    text_state_set_string(&st, "x", true, 2, false);
    text_state_clear(&st);
    CHECK(CUR(2) == NULL && !st.has_file);

    /* Countdown: string or the file's first line; a string replaces a file. */
    text_state_set_file(&st, file, 3);
    CHECK(IS(text_state_current(&st, false, 0), "one"));
    CHECK(text_state_set_string(&st, "c", false, 0, false) == 0);
    CHECK(IS(text_state_current(&st, false, 0), "c") && !st.has_file);

    text_state_clear(&st);
}

int main(void) {
    test_heuristic();
    test_load();
    test_escape();
    test_compose();
    test_state();

    for (size_t i = 0; i < sizeof TMP_FILES / sizeof TMP_FILES[0]; i++)
        remove(TMP_FILES[i]);

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("test_text: OK\n");
    return 0;
}
