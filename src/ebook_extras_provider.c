#include <stdio.h>
#include <string.h>

#include "quirewise/core/core.h"
#include "quirewise/ebook_extras/ebook_extras.h"

#include "ebook_extras_reader.h"

static const char *const qw_extra_formats[] = {"mdx", "htmlz", "txtz",
                                               "pmlz"};
static const QwExtension qw_extra_extensions[] = {
    {".mdx", "mdx"}, {".htmlz", "htmlz"}, {".txtz", "txtz"},
    {".pmlz", "pmlz"}};

static const char *qw_extra_basename(const char *path) {
    const char *slash;
    const char *backslash;
    const char *base;
    if (path == NULL) {
        return "ebook";
    }
    slash = strrchr(path, '/');
    backslash = strrchr(path, '\\');
    base = path;
    if (slash != NULL && slash + 1 > base) {
        base = slash + 1;
    }
    if (backslash != NULL && backslash + 1 > base) {
        base = backslash + 1;
    }
    return base[0] != '\0' ? base : "ebook";
}

static int qw_extra_status_to_core(int reader_status, QwReport *report,
                                   const char *code) {
    QwStatus status;
    switch (reader_status) {
    case QWEBOOK_EXTRAS_READER_INVALID_ARGUMENT:
        status = QW_STATUS_ERR_INVALID_ARGUMENT;
        break;
    case QWEBOOK_EXTRAS_READER_OUT_OF_MEMORY:
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        break;
    case QWEBOOK_EXTRAS_READER_FORMAT:
        status = QW_STATUS_ERR_FORMAT;
        break;
    case QWEBOOK_EXTRAS_READER_UNSUPPORTED:
        status = QW_STATUS_ERR_UNSUPPORTED;
        break;
    case QWEBOOK_EXTRAS_READER_RESOURCE_LIMIT:
        status = QW_STATUS_ERR_RESOURCE_LIMIT;
        break;
    case QWEBOOK_EXTRAS_READER_DECODE:
        status = QW_STATUS_ERR_DECODE;
        break;
    default:
        status = QW_STATUS_ERR_INTERNAL;
        break;
    }
    if (report != NULL) {
        qw_report_add_error(report, status, code,
                            "the ebook extractor rejected the input");
    }
    return status;
}

static int qw_extra_read(const QwProvider *provider, QwSource *source,
                         const QwReadOptions *options,
                         QwDocumentBuilder *builder, QwReport *report) {
    QwBuffer raw;
    QwLimits limits;
    QwError error;
    QwEbookExtrasReaderResult extra;
    QwArena *arena;
    QwSection *section;
    QwMetadata *metadata;
    const char *format;
    const char *path;
    int status;

    (void)provider;
    if (options != NULL && options->has_page_range) {
        if (report != NULL) {
            qw_report_add_error(report, QW_STATUS_ERR_UNSUPPORTED,
                                "ebook_extras/page_range_unsupported",
                                "the extracted ebook has no page model");
        }
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    format = options != NULL && options->format_hint != NULL
                 ? options->format_hint
                 : "txtz";
    path = options != NULL ? options->source_path : NULL;
    qw_limits_init(&limits);
    if (options != NULL) {
        limits = options->limits;
    }
    qw_limits_apply_defaults(&limits);
    qw_buffer_init(&raw);
    qw_error_clear(&error);
    status = qw_source_read_all(source, &raw, &limits, &error);
    if (status != QW_STATUS_OK) {
        if (report != NULL) {
            qw_report_set_error(report, &error);
        }
        qw_buffer_free(&raw);
        return status;
    }
    memset(&extra, 0, sizeof(extra));
    status = qwebook_extras_reader_extract(raw.data, raw.size, format, &extra);
    if (status != QWEBOOK_EXTRAS_READER_OK) {
        qw_buffer_free(&raw);
        return qw_extra_status_to_core(status, report,
                                       "ebook_extras/extract_failed");
    }
    status = qw_document_builder_set_source(builder, format, raw.size, path);
    if (status == QW_STATUS_OK) {
        status = qw_document_builder_enable_view(builder, QW_VIEW_FLOW);
    }
    if (status != QW_STATUS_OK) {
        qwebook_extras_reader_result_free(&extra);
        qw_buffer_free(&raw);
        return status;
    }
    arena = qw_document_builder_arena(builder);
    metadata = qw_document_builder_metadata(builder);
    if (metadata != NULL) {
        metadata->title = qw_arena_strdup(
            arena, extra.title != NULL ? extra.title : qw_extra_basename(path));
    }
    section = qw_builder_add_flow_section(builder);
    if (section == NULL) {
        qwebook_extras_reader_result_free(&extra);
        qw_buffer_free(&raw);
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    if (extra.is_html) {
        QwBlock *block = qw_flow_section_add_block(section, QW_BLOCK_CODE);
        QwRun *run = block != NULL ? qw_block_add_run(block) : NULL;
        char *text = (char *)qw_arena_alloc(arena, extra.size + 1u, 1);
        if (block == NULL || run == NULL || text == NULL) {
            qwebook_extras_reader_result_free(&extra);
            qw_buffer_free(&raw);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        memcpy(text, extra.data, extra.size);
        text[extra.size] = '\0';
        block->language = qw_arena_strdup(arena, "html");
        run->text = text;
        (void)qw_document_builder_add_warning(
            builder, "ebook_extras/raw_html",
            "the dictionary/book HTML is preserved as a code block", NULL);
    } else {
        size_t start = 0u;
        size_t index;
        for (index = 0u; index <= extra.size; index++) {
            if (index == extra.size || extra.data[index] == '\n' ||
                extra.data[index] == '\r') {
                size_t length = index - start;
                if (length > 0u) {
                    QwBlock *block =
                        qw_flow_section_add_block(section, QW_BLOCK_PARAGRAPH);
                    QwRun *run = block != NULL ? qw_block_add_run(block) : NULL;
                    char *text = (char *)qw_arena_alloc(arena, length + 1u, 1);
                    if (block == NULL || run == NULL || text == NULL) {
                        qwebook_extras_reader_result_free(&extra);
                        qw_buffer_free(&raw);
                        return QW_STATUS_ERR_OUT_OF_MEMORY;
                    }
                    memcpy(text, extra.data + start, length);
                    text[length] = '\0';
                    run->text = text;
                }
                start = index + 1u;
                if (index < extra.size && extra.data[index] == '\r' &&
                    index + 1u < extra.size && extra.data[index + 1u] == '\n') {
                    index++;
                    start = index + 1u;
                }
            }
        }
        (void)qw_document_builder_add_warning(
            builder, "ebook_extras/text_projection",
            "the extracted text is projected as line paragraphs", NULL);
    }
    if (report != NULL) {
        QwMetrics *metrics = qw_report_metrics(report);
        metrics->bytes_read = raw.size;
        metrics->blocks = 1u;
    }
    qwebook_extras_reader_result_free(&extra);
    qw_buffer_free(&raw);
    return QW_STATUS_OK;
}

static const QwProvider qw_extra_provider_descriptor = {
    "ebook-extras",
    "1",
    qw_extra_formats,
    sizeof(qw_extra_formats) / sizeof(qw_extra_formats[0]),
    qw_extra_extensions,
    sizeof(qw_extra_extensions) / sizeof(qw_extra_extensions[0]),
    {QW_VIEW_MASK(QW_VIEW_FLOW), QW_TIER_T2, QW_QUALITY_C, 0, qw_extra_read},
    {NULL, 0, QW_VIEW_MASK(QW_VIEW_FLOW), QW_VIEW_MASK(QW_VIEW_FLOW), 0,
     QW_TIER_T3, QW_QUALITY_C, NULL},
    {0, 0, 0, 0, 0, 0, 0},
    {"corpus/quirewise-ebook/ebook-extras@1.0", NULL, 0, "reports/quirewise-ebook/ebook-extras.json"},
    NULL,
    0};

const QwProvider *quirewise_ebook_extras_provider(void) {
    return &qw_extra_provider_descriptor;
}

QwStatus quirewise_ebook_extras_register(QwError *error) {
    return qw_registry_register(&qw_extra_provider_descriptor, error);
}


