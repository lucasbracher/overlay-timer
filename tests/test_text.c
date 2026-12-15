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
    char **l; int n;

    text_load("just a string", &l, &n);
    CHECK(n == 1 && strcmp(l[0], "just a string") == 0);
    text_free(l, n);

    text_load(".", &l, &n); /* directory: literal */
    CHECK(n == 1 && strcmp(l[0], ".") == 0);
    text_free(l, n);

    text_load("test_text_does_not_exist.txt", &l, &n);
    CHECK(n == 1 && strcmp(l[0], "test_text_does_not_exist.txt") == 0);
    text_free(l, n);

    const char *p = write_tmp("test_text_a.txt", "one\r\ntwo\n\nfour\n", 15);
    text_load(p, &l, &n);
    CHECK(n == 4);
    CHECK(n == 4 && strcmp(l[0], "one") == 0 && strcmp(l[1], "two") == 0 &&
          l[2][0] == '\0' && strcmp(l[3], "four") == 0);
    text_free(l, n);

    p = write_tmp("test_text_nonl.txt", "x\ny", 3);
    text_load(p, &l, &n);
    CHECK(n == 2 && strcmp(l[1], "y") == 0);
    text_free(l, n);

    p = write_tmp("test_text_empty.txt", "", 0);
    text_load(p, &l, &n);
    CHECK(n == 0);
    text_free(l, n);

    p = write_tmp("test_text_bin.dat", "ab\0cd", 5);
    text_load(p, &l, &n);
    CHECK(n == 1 && strcmp(l[0], p) == 0);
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

int main(void) {
    test_heuristic();
    test_load();
    test_escape();
    test_compose();

    for (size_t i = 0; i < sizeof TMP_FILES / sizeof TMP_FILES[0]; i++)
        remove(TMP_FILES[i]);

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("test_text: OK\n");
    return 0;
}
