#include "platform/drop_filter.h"

#include <stdio.h>
#include <string.h>

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "CHECK failed at line %d: %s\n", __LINE__, #condition); \
        return 1; \
    } \
} while (0)

int main(void)
{
    char out[160];

    /* plain file path is single-quoted with trailing space */
    size_t length = drop_filter_text("/home/user/file.txt", true, out, sizeof(out));
    CHECK(strcmp(out, "'/home/user/file.txt' ") == 0);
    CHECK(length == strlen(out));

    /* embedded single quote uses the shell-safe endquote-escape-reopen sequence */
    length = drop_filter_text("/tmp/file's", true, out, sizeof(out));
    CHECK(strcmp(out, "'/tmp/file'\\''s' ") == 0);
    CHECK(length == strlen(out));

    /* shell metacharacters are literal inside single quotes: no escaping, no execution */
    length = drop_filter_text("/tmp/a;rm -rf $HOME `id`", true, out, sizeof(out));
    CHECK(strcmp(out, "'/tmp/a;rm -rf $HOME `id`' ") == 0);

    /* newline terminates the payload (paste-injection guard) */
    length = drop_filter_text("/tmp/a\nmalicious command", true, out, sizeof(out));
    CHECK(strcmp(out, "'/tmp/a' ") == 0);

    /* control characters terminate file payloads rather than pass through */
    length = drop_filter_text("/tmp/a\x1b[200~evil", true, out, sizeof(out));
    CHECK(strcmp(out, "'/tmp/a' ") == 0);

    /* text drops strip control characters entirely */
    length = drop_filter_text("hello\x01\x1bworld", false, out, sizeof(out));
    CHECK(strcmp(out, "helloworld") == 0);

    /* text drop newline stops payload */
    length = drop_filter_text("abc\ndef", false, out, sizeof(out));
    CHECK(strcmp(out, "abc") == 0);

    /* tiny capacity never overflows and stays NUL-terminated */
    length = drop_filter_text("/very/long/path/that/overflows", true, out, 8);
    CHECK(length <= 8);
    CHECK(out[7] == '\0' || strlen(out) < 8);

    /* NULL input is safe */
    length = drop_filter_text(NULL, true, out, sizeof(out));
    CHECK(length == 0);

    puts("drop filter tests passed");
    return 0;
}
