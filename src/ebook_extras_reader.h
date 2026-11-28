#ifndef QUIREWISE_EBOOK_EXTRAS_READER_H
#define QUIREWISE_EBOOK_EXTRAS_READER_H

#include <stddef.h>
#include <stdint.h>

#define QWEBOOK_EXTRAS_READER_OK 0
#define QWEBOOK_EXTRAS_READER_INVALID_ARGUMENT (-1)
#define QWEBOOK_EXTRAS_READER_OUT_OF_MEMORY (-2)
#define QWEBOOK_EXTRAS_READER_FORMAT (-3)
#define QWEBOOK_EXTRAS_READER_UNSUPPORTED (-4)
#define QWEBOOK_EXTRAS_READER_RESOURCE_LIMIT (-5)
#define QWEBOOK_EXTRAS_READER_DECODE (-6)

typedef struct QwEbookExtrasReaderResult {
    uint8_t *data;       /* malloc-owned extracted HTML/text */
    size_t size;
    int is_html;
    char *title;         /* optional malloc-owned title */
    size_t title_size;
} QwEbookExtrasReaderResult;

int qwebook_extras_reader_extract(const void *data, size_t size, const char *format,
                           QwEbookExtrasReaderResult *out_result);
void qwebook_extras_reader_result_free(QwEbookExtrasReaderResult *result);

#ifdef __cplusplus
}
#endif

#endif /* QUIREWISE_EBOOK_EXTRAS_READER_H */



