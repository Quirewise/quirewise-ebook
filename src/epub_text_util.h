#ifndef QUIREWISE_EBOOK_EPUB_TEXT_UTIL_H
#define QUIREWISE_EBOOK_EPUB_TEXT_UTIL_H

/* Private EPUB text helpers shared by the reader translation units. */
#include "ebook_internal.h"

int qw_epub_token(const char *list, const char *wanted);
void qw_epub_append_text(QwBuffer *buffer, const char *text, size_t size);
void qw_epub_strip_tags(QwBuffer *out, const char *start, size_t size);

#endif /* QUIREWISE_EBOOK_EPUB_TEXT_UTIL_H */
