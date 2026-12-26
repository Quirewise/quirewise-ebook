#include <string.h>

#include "epub_text_util.h"

int qw_epub_token(const char *list, const char *wanted) {
    size_t n = strlen(wanted);
    while (list && *list) {
        size_t length;
        list += strspn(list, " \t\r\n");
        length = strcspn(list, " \t\r\n");
        if (length == n && !memcmp(list, wanted, n)) return 1;
        list += length;
    }
    return 0;
}

/* Appends text with whitespace runs collapsed to one space, keeping a single
 * leading/trailing space so inline elements stay separated. */
static void qw_epub_append_space(QwBuffer *buffer) {
    if (buffer->size > 0 && buffer->data[buffer->size - 1u] == ' ') {
        return;
    }
    qw_buffer_append_byte(buffer, ' ');
}

void qw_epub_append_text(QwBuffer *buffer, const char *text, size_t size) {
    size_t i = 0;
    int pending_space = 0;
    if (size > 0 && (text[0] == ' ' || text[0] == '\t' || text[0] == '\n' ||
                     text[0] == '\r')) {
        qw_epub_append_space(buffer);
    }
    while (i < size) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == 0x0C) {
            pending_space = 1;
            i++;
            continue;
        }
        if (pending_space) {
            qw_epub_append_space(buffer);
            pending_space = 0;
        }
        qw_buffer_append_byte(buffer, c);
        i++;
    }
    if (pending_space) {
        qw_epub_append_space(buffer);
    }
}

void qw_epub_strip_tags(QwBuffer *out, const char *start, size_t size) {
    size_t i = 0;
    int pending_space = 0;
    while (i < size) {
        unsigned char c = (unsigned char)start[i];
        if (c == '<') {
            while (i < size && start[i] != '>') {
                i++;
            }
            if (i < size) {
                i++;
            }
            pending_space = out->size > 0;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            pending_space = out->size > 0;
            i++;
            continue;
        }
        if (pending_space) {
            qw_buffer_append_byte(out, ' ');
            pending_space = 0;
        }
        qw_buffer_append_byte(out, (char)c);
        i++;
    }
}
