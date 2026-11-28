/*
 * The only translation unit that includes the restored v0.3 ebook headers.
 */

#include <stdlib.h>
#include <string.h>

#include "quirewise/ebook/internal/htmlz.h"
#include "quirewise/ebook/internal/mdx.h"
#include "quirewise/ebook/internal/pml.h"
#include "quirewise/ebook/internal/text_archive.h"

#include "ebook_extras_reader.h"

static int qwebook_extras_reader_norm(int status) {
    switch (status) {
    case 0:
        return QWEBOOK_EXTRAS_READER_OK;
    case -1:
        return QWEBOOK_EXTRAS_READER_INVALID_ARGUMENT;
    case -2:
        return QWEBOOK_EXTRAS_READER_OUT_OF_MEMORY;
    case -3:
        return QWEBOOK_EXTRAS_READER_FORMAT;
    case -4:
        return QWEBOOK_EXTRAS_READER_FORMAT;
    case -5:
        return QWEBOOK_EXTRAS_READER_UNSUPPORTED;
    case -6:
        return QWEBOOK_EXTRAS_READER_DECODE;
    case -11:
        return QWEBOOK_EXTRAS_READER_RESOURCE_LIMIT;
    default:
        return QWEBOOK_EXTRAS_READER_FORMAT;
    }
}

static int qwebook_extras_reader_copy(QwEbookExtrasReaderResult *out, const void *data,
                               size_t size, int is_html, const char *title,
                               size_t title_size) {
    memset(out, 0, sizeof(*out));
    out->data = (uint8_t *)malloc(size > 0u ? size : 1u);
    if (out->data == NULL) {
        return QWEBOOK_EXTRAS_READER_OUT_OF_MEMORY;
    }
    if (size > 0u && data != NULL) {
        memcpy(out->data, data, size);
    }
    out->size = size;
    out->is_html = is_html;
    if (title != NULL && title_size > 0u) {
        out->title = (char *)malloc(title_size + 1u);
        if (out->title == NULL) {
            free(out->data);
            memset(out, 0, sizeof(*out));
            return QWEBOOK_EXTRAS_READER_OUT_OF_MEMORY;
        }
        memcpy(out->title, title, title_size);
        out->title[title_size] = '\0';
        out->title_size = title_size;
    }
    return QWEBOOK_EXTRAS_READER_OK;
}

static int qwebook_extras_reader_mdx(const void *data, size_t size,
                              QwEbookExtrasReaderResult *out) {
    QwMdxDocument *document = NULL;
    const uint8_t *html = NULL;
    size_t html_size = 0u;
    const char *title;
    int status = (int)qwebook_mdx_parse(data, size, &document, NULL, 0u);
    if (status != QW_MDX_OK) {
        qwebook_mdx_document_free(document);
        return qwebook_extras_reader_norm(status);
    }
    status = (int)qwebook_mdx_document_html(document, &html, &html_size);
    if (status != QW_MDX_OK) {
        qwebook_mdx_document_free(document);
        return qwebook_extras_reader_norm(status);
    }
    title = qwebook_mdx_document_title(document);
    status = qwebook_extras_reader_copy(out, html, html_size, 1, title,
                                 title != NULL ? strlen(title) : 0u);
    qwebook_mdx_document_free(document);
    return status;
}

static int qwebook_extras_reader_htmlz(const void *data, size_t size,
                                QwEbookExtrasReaderResult *out) {
    QwHtmlzDocument document;
    int status;
    memset(&document, 0, sizeof(document));
    status = (int)qwebook_htmlz_extract_primary_document(data, size, &document, NULL);
    if (status != QW_HTMLZ_OK) {
        qwebook_htmlz_document_free(&document);
        return qwebook_extras_reader_norm(status);
    }
    status = qwebook_extras_reader_copy(out, document.html_bytes, document.html_size,
                                 1, (const char *)document.member_name_bytes,
                                 document.member_name_size);
    qwebook_htmlz_document_free(&document);
    return status;
}

static int qwebook_extras_reader_text(const void *data, size_t size,
                               QwTextArchiveKind kind,
                               QwEbookExtrasReaderResult *out) {
    QwTextArchiveDocument document;
    int status;
    memset(&document, 0, sizeof(document));
    status = (int)qwebook_text_archive_extract_primary(data, size, kind, &document,
                                                  NULL);
    if (status != QW_TEXT_ARCHIVE_OK) {
        qwebook_text_archive_document_free(&document);
        return qwebook_extras_reader_norm(status);
    }
    if (kind == QW_TEXT_ARCHIVE_PMLZ) {
        QwPmlDocument pml;
        int pml_status;
        memset(&pml, 0, sizeof(pml));
        pml_status = (int)qwebook_pml_parse(document.text_bytes, document.text_size,
                                       &pml);
        if (pml_status != QW_PML_OK) {
            qwebook_text_archive_document_free(&document);
            return qwebook_extras_reader_norm(pml_status);
        }
        status = qwebook_extras_reader_copy(out, pml.text_bytes, pml.text_size, 0,
                                     (const char *)document.member_name_bytes,
                                     document.member_name_size);
        qwebook_pml_document_free(&pml);
    } else {
        status = qwebook_extras_reader_copy(out, document.text_bytes,
                                     document.text_size, 0,
                                     (const char *)document.member_name_bytes,
                                     document.member_name_size);
    }
    qwebook_text_archive_document_free(&document);
    return status;
}

int qwebook_extras_reader_extract(const void *data, size_t size, const char *format,
                           QwEbookExtrasReaderResult *out_result) {
    if (data == NULL || size == 0u || format == NULL || out_result == NULL) {
        return QWEBOOK_EXTRAS_READER_INVALID_ARGUMENT;
    }
    memset(out_result, 0, sizeof(*out_result));
    if (strcmp(format, "mdx") == 0) {
        return qwebook_extras_reader_mdx(data, size, out_result);
    }
    if (strcmp(format, "htmlz") == 0) {
        return qwebook_extras_reader_htmlz(data, size, out_result);
    }
    if (strcmp(format, "txtz") == 0) {
        return qwebook_extras_reader_text(data, size, QW_TEXT_ARCHIVE_TXTZ,
                                   out_result);
    }
    if (strcmp(format, "pmlz") == 0) {
        return qwebook_extras_reader_text(data, size, QW_TEXT_ARCHIVE_PMLZ,
                                   out_result);
    }
    return QWEBOOK_EXTRAS_READER_UNSUPPORTED;
}

void qwebook_extras_reader_result_free(QwEbookExtrasReaderResult *result) {
    if (result == NULL) {
        return;
    }
    free(result->data);
    free(result->title);
    memset(result, 0, sizeof(*result));
}



