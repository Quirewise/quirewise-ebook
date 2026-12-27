/* EPUB provider tests over synthesized fixtures. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quirewise/core/core.h"
#include "quirewise/core/zip_write.h"
#include "quirewise/ebook/ebook.h"
#include "epub_fixtures.h"
#include "fb2_fixtures.h"
#include "mobi_fixtures.h"

static int g_failures;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            g_failures++;                                                       \
        }                                                                       \
    } while (0)

static QwDocument *read_epub(const unsigned char *data, size_t size,
                             QwReport *report, int *status_out) {
    QwReadOptions options;
    QwSource source;
    QwDocument *document = NULL;
    int status;

    qw_read_options_init(&options);
    options.format_hint = "epub";
    qw_source_memory(data, size, &source);
    status = qw_read(&source, &options, &document, report);
    qw_source_close(&source);
    if (status_out != NULL) {
        *status_out = status;
    }
    return document;
}

static const QwSection *first_section(const QwDocument *document) {
    const QwFlowView *flow = qw_document_flow(document);
    if (flow == NULL || flow->section_count == 0) {
        return NULL;
    }
    return &flow->sections[0];
}

static const QwBlock *find_block(const QwSection *section, QwBlockKind kind,
                                 const char *text) {
    size_t i;
    for (i = 0; i < section->block_count; i++) {
        const QwBlock *block = &section->blocks[i];
        size_t r;
        char buffer[1024];
        size_t used = 0;
        buffer[0] = '\0';
        if (block->kind != kind) {
            continue;
        }
        if (kind == QW_BLOCK_TABLE || kind == QW_BLOCK_FIGURE ||
            kind == QW_BLOCK_PAGE_BREAK || kind == QW_BLOCK_HR) {
            return block;
        }
        for (r = 0; r < block->run_count; r++) {
            const char *value = block->runs[r].text;
            size_t length = value != NULL ? strlen(value) : 0;
            if (used + length + 1u >= sizeof(buffer)) {
                break;
            }
            if (value != NULL) {
                memcpy(buffer + used, value, length);
                used += length;
                buffer[used] = '\0';
            }
        }
        if (text == NULL || strstr(buffer, text) != NULL) {
            return block;
        }
    }
    return NULL;
}

static size_t block_kind_count(const QwSection *section, QwBlockKind kind) {
    size_t i;
    size_t count = 0;
    for (i = 0; i < section->block_count; i++) {
        if (section->blocks[i].kind == kind) {
            count++;
        }
    }
    return count;
}

/* --------------------------------------------------------- test writer --- */

static const char *const test_writer_targets[] = {"txt"};

static int test_writer_run(const QwProvider *provider, const QwDocument *document,
                           const QwWriteOptions *options, QwSink *sink,
                           QwReport *report) {
    const QwFlowView *flow = qw_document_flow(document);
    size_t section_index;
    (void)provider;
    (void)options;
    (void)report;
    if (flow == NULL) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    for (section_index = 0; section_index < flow->section_count; section_index++) {
        const QwSection *section = &flow->sections[section_index];
        size_t block_index;
        for (block_index = 0; block_index < section->block_count; block_index++) {
            const QwBlock *block = &section->blocks[block_index];
            size_t run_index;
            if (block_index > 0 &&
                sink->write(sink->ctx, "\n", 1) != QW_STATUS_OK) {
                return QW_STATUS_ERR_IO;
            }
            for (run_index = 0; run_index < block->run_count; run_index++) {
                const char *text = block->runs[run_index].text;
                if (text != NULL &&
                    sink->write(sink->ctx, text, strlen(text)) != QW_STATUS_OK) {
                    return QW_STATUS_ERR_IO;
                }
            }
        }
    }
    return QW_STATUS_OK;
}

static const QwProvider test_writer = {
    "ebookcheck",
    "1",
    NULL,
    0,
    NULL,
    0,
    {0, 0, 0, 0, NULL},
    {test_writer_targets, 1, QW_VIEW_MASK(QW_VIEW_FLOW),
     QW_VIEW_MASK(QW_VIEW_FLOW), QW_FEATURE_TEXT, QW_TIER_T2, QW_QUALITY_B,
     test_writer_run},
    {0, 0, 0, 0, 0, 0},
    {"corpus/quirewise-ebook/epub@1.0", NULL, 0, "reports/quirewise-ebook/epub.json"},
    NULL,
    0};

/* ---------------------------------------------------------------- tests --- */

static void check_registry(void) {
    QwError error;
    qw_error_clear(&error);
    qw_registry_clear();
    CHECK(qw_registry_register(&test_writer, &error) == QW_STATUS_OK);
    CHECK(quirewise_ebook_register_all(&error) == QW_STATUS_OK);
    CHECK(quirewise_ebook_register_all(&error) == QW_STATUS_OK);
    CHECK(qw_registry_find_reader_for_format("epub") ==
          quirewise_epub_provider());
}

static void check_note_links(const QwDocument *document) {
    const QwSection *section = first_section(document);
    const QwBlock *first, *second, *paragraph;
    CHECK(section != NULL);
    if (!section) return;
    CHECK(block_kind_count(section, QW_BLOCK_FOOTNOTE) == 2);
    first = find_block(section, QW_BLOCK_FOOTNOTE, "Local note");
    second = find_block(section, QW_BLOCK_FOOTNOTE, "Other note");
    paragraph = find_block(section, QW_BLOCK_PARAGRAPH, "LocalRemote");
    CHECK(first && second && paragraph);
    CHECK(find_block(section, QW_BLOCK_PARAGRAPH, "Ordinary aside") != NULL);
    if (!first || !second || !paragraph) return;
    CHECK(paragraph < first && first < second);
    CHECK(paragraph->run_count == 2);
    if (paragraph->run_count == 2) {
        const char *a = paragraph->runs[0].href, *b = paragraph->runs[1].href;
        CHECK(a && a[0] == '#' && first->id && !strcmp(a + 1, first->id));
        CHECK(b && b[0] == '#' && second->id && !strcmp(b + 1, second->id));
    }
    {
        const QwBlock *heading = find_block(section, QW_BLOCK_HEADING, "Destination");
        const QwBlock *link = find_block(section, QW_BLOCK_PARAGRAPH, "Visit");
        const QwBlock *para = find_block(section, QW_BLOCK_PARAGRAPH, "Body target");
        const QwBlock *jump = find_block(section, QW_BLOCK_PARAGRAPH, "Jump");
        CHECK(para && para->id && jump && jump->run_count == 1 &&
              jump->runs[0].href && jump->runs[0].href[0] == '#' &&
              !strcmp(jump->runs[0].href + 1, para->id));
        CHECK(heading && heading->id && link && link->run_count == 1 &&
              link->runs[0].href && link->runs[0].href[0] == '#' &&
              !strcmp(link->runs[0].href + 1, heading->id));
    }
    CHECK(second->run_count && (second->runs[0].style.flags & QW_STYLE_BOLD));
}

static int warning_count(const QwReport *report, const char *code) {
    size_t i;
    int count = 0;
    for (i = 0; i < qw_report_warning_count(report); ++i) {
        const QwWarning *warning = qw_report_warning(report, i);
        if (warning && warning->code && !strcmp(warning->code, code)) ++count;
    }
    return count;
}

static void check_epub_notes(int ambiguous) {
    static const char container[] =
        "<container><rootfiles><rootfile full-path=\"OPS/book.opf\" "
        "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
    static const char package[] =
        "<package><metadata/><manifest>"
        "<item id=\"n\" href=\"notes.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "<item id=\"b\" href=\"text/body.xhtml\" media-type=\"application/xhtml+xml\"/>"
        "</manifest><spine><itemref idref=\"b\"/><itemref idref=\"n\"/></spine></package>";
    static const char body[] =
        "<html xmlns:e=\"http://www.idpf.org/2007/ops\"><body>"
        "<p><a e:type=\"noteref\" href=\"#fn\">Local</a>"
        "<a e:type=\"noteref\" href=\"../notes.xhtml#fn\">Remote</a></p>"
        "<h1 id=\"target\">Start</h1>"
        "<p><a href=\"../notes.xhtml#target\">Visit</a></p>"
        "<p><a href=\"../notes.xhtml#body\">Jump</a></p>"
        "<aside id=\"fn\" e:type=\"annotation footnote\">Local note</aside>"
        "<aside class=\"not-footnote\"><p>Ordinary aside</p></aside></body></html>";
    static const char notes[] =
        "<html><body><h2 id=\"target\">Destination</h2><p id=\"body\">Body target</p><aside id=\"fn\" role=\"doc-footnote\">"
        "<p><strong>Other note</strong></p></aside></body></html>";
    static const char conflicts[] =
        "<html xmlns:e=\"http://www.idpf.org/2007/ops\"><body>"
        "<p><a href=\"#fn\">Duplicate</a><a e:type=\"noteref\" href=\"#none\">Missing</a>"
        "<a href=\"#section\">Ordinary</a></p>"
        "<aside class=\"footnote\" id=\"fn\">One</aside>"
        "<aside class=\"footnote\" id=\"fn\">Two</aside></body></html>";
    const char *chapter = ambiguous ? conflicts : body;
    QwArena *arena = qw_arena_create(4096);
    QwZipWriter *zip = qw_zip_writer_create(arena);
    QwBuffer book, output;
    QwDocument *doc, *again;
    QwReport *report = qw_report_create();
    QwWriteOptions options;
    QwSink sink;
    int status;
    qw_buffer_init(&book);
    qw_buffer_init(&output);
    CHECK(zip != NULL);
    if (!zip) { qw_arena_destroy(arena); qw_report_destroy(report); return; }
    CHECK(qw_zip_writer_add(zip, "mimetype", "application/epub+zip", 20) == QW_STATUS_OK);
    CHECK(qw_zip_writer_add(zip, "META-INF/container.xml", container, sizeof(container)-1) == QW_STATUS_OK);
    CHECK(qw_zip_writer_add(zip, "OPS/book.opf", package, sizeof(package)-1) == QW_STATUS_OK);
    CHECK(qw_zip_writer_add(zip, "OPS/notes.xhtml", notes, sizeof(notes)-1) == QW_STATUS_OK);
    CHECK(qw_zip_writer_add(zip, "OPS/text/body.xhtml", chapter, strlen(chapter)) == QW_STATUS_OK);
    CHECK(qw_zip_writer_finish(zip, &book) == QW_STATUS_OK);
    qw_arena_destroy(arena);
    doc = read_epub(book.data, book.size, report, &status);
    qw_buffer_free(&book);
    CHECK(warning_count(report, "ebook/ambiguous_footnote") == ambiguous);
    CHECK(warning_count(report, "ebook/missing_footnote") == ambiguous);
    qw_report_destroy(report);
    CHECK(status == QW_STATUS_OK && doc);
    if (!doc) return;
    if (ambiguous) {
        const QwSection *section = first_section(doc);
        const QwBlock *p = section ? find_block(section, QW_BLOCK_PARAGRAPH, "Duplicate") : NULL;
        CHECK(p && p->run_count == 3);
        if (p && p->run_count == 3) {
            CHECK(p->runs[0].href && !strcmp(p->runs[0].href, "#fn"));
            CHECK(p->runs[1].href && !strcmp(p->runs[1].href, "#none"));
            CHECK(p->runs[2].href && !strcmp(p->runs[2].href, "#section"));
        }
        qw_document_free(doc);
        return;
    }
    check_note_links(doc);
    qw_write_options_init(&options);
    status = qw_sink_memory(&output, &sink);
    CHECK(status == QW_STATUS_OK);
    if (status == QW_STATUS_OK) {
        report = qw_report_create();
        CHECK(report != NULL);
        CHECK(qw_write(doc, "epub", &options, &sink, report) == QW_STATUS_OK);
        CHECK(qw_report_loss_severity(report, (QwLossFeature)QW_FEATURE_FOOTNOTE)
              == QW_LOSS_NONE);
        qw_report_destroy(report);
        CHECK(qw_sink_close(&sink) == QW_STATUS_OK);
        again = read_epub(output.data, output.size, NULL, &status);
        CHECK(status == QW_STATUS_OK && again);
        if (again) check_note_links(again);
        qw_document_free(again);
    }
    qw_document_free(doc);
    qw_buffer_free(&output);
}

static void check_basic(void) {
    QwReport *report = qw_report_create();
    QwDocument *document;
    const QwSection *section;
    int status = 0;

    document = read_epub(qw_epub_fixture_basic, qw_epub_fixture_basic_size,
                         report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    if (document == NULL) {
        qw_report_destroy(report);
        return;
    }
    section = first_section(document);
    CHECK(section != NULL);
    if (section != NULL) {
        const QwBlock *heading = find_block(section, QW_BLOCK_HEADING,
                                            "Chapter One");
        const QwBlock *paragraph = find_block(section, QW_BLOCK_PARAGRAPH,
                                             "Plain text");
        const QwBlock *table = find_block(section, QW_BLOCK_TABLE, NULL);
        const QwBlock *code = find_block(section, QW_BLOCK_CODE, "int main");
        const QwBlock *figure = find_block(section, QW_BLOCK_FIGURE, NULL);
        const QwBlock *quote = find_block(section, QW_BLOCK_QUOTE, "Quoted");
        CHECK(heading != NULL && heading->heading_level == 1);
        CHECK(block_kind_count(section, QW_BLOCK_HEADING) == 2);
        CHECK(paragraph != NULL);
        if (paragraph != NULL) {
            size_t i;
            int bold = 0;
            int italic = 0;
            int link = 0;
            for (i = 0; i < paragraph->run_count; i++) {
                if (paragraph->runs[i].style.flags & QW_STYLE_BOLD) {
                    bold = 1;
                }
                if (paragraph->runs[i].style.flags & QW_STYLE_ITALIC) {
                    italic = 1;
                }
                if (paragraph->runs[i].href != NULL &&
                    strcmp(paragraph->runs[i].href,
                           "https://quirewise.example/book") == 0) {
                    link = 1;
                }
            }
            CHECK(bold);
            CHECK(italic);
            CHECK(link);
        }
        CHECK(block_kind_count(section, QW_BLOCK_LIST) == 3);
        {
            size_t i;
            int nested = 0;
            for (i = 0; i < section->block_count; i++) {
                if (section->blocks[i].kind == QW_BLOCK_LIST &&
                    section->blocks[i].list.level == 2) {
                    nested = 1;
                }
            }
            CHECK(nested);
        }
        CHECK(table != NULL);
        if (table != NULL) {
            const QwCell *name = qw_table_cell((QwBlock *)table, 0, 0);
            const QwCell *system = qw_table_cell((QwBlock *)table, 1, 0);
            CHECK(table->table.row_count == 2);
            CHECK(table->table.column_count == 2);
            CHECK(table->table.has_header == 1);
            CHECK(name != NULL && name->text != NULL &&
                  strcmp(name->text, "Name") == 0);
            CHECK(system != NULL && system->text != NULL &&
                  strcmp(system->text, "System") == 0);
        }
        CHECK(code != NULL);
        if (code != NULL) {
            CHECK(code->language != NULL && strcmp(code->language, "c") == 0);
            CHECK(code->runs[0].text != NULL &&
                  strstr(code->runs[0].text, "int main") != NULL);
        }
        CHECK(figure != NULL);
        if (figure != NULL) {
            CHECK(figure->figure.image.href != NULL &&
                  strcmp(figure->figure.image.href,
                         "OEBPS/images/pic.png") == 0);
            CHECK(figure->figure.image.data != NULL &&
                  figure->figure.image.size > 0u);
            CHECK(figure->figure.image.alt != NULL &&
                  strstr(figure->figure.image.alt, "blue square") != NULL);
            CHECK(figure->figure.caption != NULL &&
                  strstr(figure->figure.caption, "Figure caption") != NULL);
        }
        CHECK(quote != NULL);
        CHECK(find_block(section, QW_BLOCK_HEADING, "Chapter Two") != NULL);
        CHECK(find_block(section, QW_BLOCK_PARAGRAPH, "Second chapter.") != NULL);
    }
    {
        const QwMetadata *metadata = qw_document_metadata(document);
        CHECK(metadata->title != NULL &&
              strcmp(metadata->title, "Ebook Title") == 0);
        CHECK(metadata->author != NULL &&
              strcmp(metadata->author, "Ebook Author") == 0);
        CHECK(metadata->language != NULL &&
              strcmp(metadata->language, "en") == 0);
        CHECK(metadata->subject != NULL &&
              strcmp(metadata->subject, "Reading") == 0);
    }
    {
        const QwProvenance *provenance = qw_document_provenance(document);
        CHECK(provenance->reader_id != NULL &&
              strcmp(provenance->reader_id, "epub") == 0);
    }
    qw_document_free(document);
    qw_report_destroy(report);
}

static void check_convert(void) {
    QwConvertOptions options;
    QwBuffer output;
    QwSink sink;
    QwSource source;
    int status;

    qw_convert_options_init(&options);
    options.format_hint = "epub";
    qw_buffer_init(&output);
    CHECK(qw_sink_memory(&output, &sink) == QW_STATUS_OK);
    CHECK(qw_source_memory(qw_epub_fixture_simple, qw_epub_fixture_simple_size,
                           &source) == QW_STATUS_OK);
    status = qw_convert(&source, "txt", &options, &sink, NULL);
    qw_source_close(&source);
    CHECK(qw_sink_close(&sink) == QW_STATUS_OK);
    CHECK(status == QW_STATUS_OK);
    if (output.data != NULL) {
        CHECK(strstr((const char *)output.data, "Simple Book") != NULL);
        CHECK(strstr((const char *)output.data, "First paragraph.") != NULL);
        CHECK(strstr((const char *)output.data, "Second paragraph.") != NULL);
    }
    qw_buffer_free(&output);
}

static void check_errors(void) {
    QwReport *report = qw_report_create();
    QwDocument *document;
    int status = 0;

    document = read_epub(qw_epub_fixture_missing_container,
                         qw_epub_fixture_missing_container_size, report,
                         &status);
    CHECK(status == QW_STATUS_ERR_FORMAT);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code, "ebook/not_epub") == 0);
    qw_document_free(document);
    qw_report_reset(report);

    document = read_epub(qw_epub_fixture_broken_chapter,
                         qw_epub_fixture_broken_chapter_size, report, &status);
    CHECK(status == QW_STATUS_ERR_FORMAT);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code, "ebook/epub_no_chapters") == 0);
    qw_document_free(document);
    qw_report_destroy(report);
}

static void check_determinism(void) {
    QwDocument *first;
    QwDocument *second;
    QwBuffer first_json;
    QwBuffer second_json;
    int status = 0;

    first = read_epub(qw_epub_fixture_basic, qw_epub_fixture_basic_size, NULL,
                      &status);
    CHECK(status == QW_STATUS_OK);
    second = read_epub(qw_epub_fixture_basic, qw_epub_fixture_basic_size, NULL,
                       &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(first != NULL && second != NULL);
    if (first != NULL && second != NULL) {
        qw_buffer_init(&first_json);
        qw_buffer_init(&second_json);
        CHECK(qw_document_serialize(first, QW_IR_FORMAT_JSON, &first_json) ==
              QW_STATUS_OK);
        CHECK(qw_document_serialize(second, QW_IR_FORMAT_JSON, &second_json) ==
              QW_STATUS_OK);
        CHECK(first_json.size == second_json.size);
        CHECK(first_json.size > 0 &&
              memcmp(first_json.data, second_json.data, first_json.size) == 0);
        qw_buffer_free(&first_json);
        qw_buffer_free(&second_json);
    }
    qw_document_free(first);
    qw_document_free(second);
}

static void check_garbage(void) {
    unsigned char garbage[256];
    size_t i;
    QwReport *report = qw_report_create();
    QwDocument *document;
    int status = 0;

    for (i = 0; i < sizeof(garbage); i++) {
        garbage[i] = (unsigned char)((i * 61u + 13u) & 0xFFu);
    }
    memcpy(garbage, "PK\x03\x04", 4);
    document = read_epub(garbage, sizeof(garbage), report, &status);
    CHECK(status != QW_STATUS_OK);
    CHECK(document == NULL);
    qw_document_free(document);
    qw_report_destroy(report);
}

static QwDocument *read_fb2(const unsigned char *data, size_t size,
                            QwReport *report, int *status_out) {
    QwReadOptions options;
    QwSource source;
    QwDocument *document = NULL;
    int status;

    qw_read_options_init(&options);
    options.format_hint = "fb2";
    qw_source_memory(data, size, &source);
    status = qw_read(&source, &options, &document, report);
    qw_source_close(&source);
    if (status_out != NULL) {
        *status_out = status;
    }
    return document;
}

static void check_fb2_basic(void) {
    QwReport *report = qw_report_create();
    QwDocument *document;
    const QwSection *section;
    int status = 0;

    document = read_fb2(qw_fb2_fixture_basic, qw_fb2_fixture_basic_size, report,
                        &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    if (document == NULL) {
        qw_report_destroy(report);
        return;
    }
    section = first_section(document);
    CHECK(section != NULL);
    if (section != NULL) {
        const QwBlock *main_title =
            find_block(section, QW_BLOCK_HEADING, "Main Title");
        const QwBlock *paragraph =
            find_block(section, QW_BLOCK_PARAGRAPH, "First paragraph");
        const QwBlock *table = find_block(section, QW_BLOCK_TABLE, NULL);
        const QwBlock *figure = find_block(section, QW_BLOCK_FIGURE, NULL);
        CHECK(main_title != NULL && main_title->heading_level == 1);
        CHECK(find_block(section, QW_BLOCK_HEADING, "Chapter One") != NULL);
        CHECK(find_block(section, QW_BLOCK_HEADING, "Chapter Two") != NULL);
        CHECK(paragraph != NULL);
        if (paragraph != NULL) {
            size_t i;
            int bold = 0;
            int italic = 0;
            int link = 0;
            for (i = 0; i < paragraph->run_count; i++) {
                if (paragraph->runs[i].style.flags & QW_STYLE_BOLD) {
                    bold = 1;
                }
                if (paragraph->runs[i].style.flags & QW_STYLE_ITALIC) {
                    italic = 1;
                }
                if (paragraph->runs[i].href != NULL &&
                    strcmp(paragraph->runs[i].href,
                           "https://quirewise.example/fb2") == 0) {
                    link = 1;
                }
            }
            CHECK(bold);
            CHECK(italic);
            CHECK(link);
        }
        CHECK(find_block(section, QW_BLOCK_PARAGRAPH, "Epigraph text.") != NULL);
        CHECK(find_block(section, QW_BLOCK_PARAGRAPH, "First verse") != NULL);
        CHECK(table != NULL);
        if (table != NULL) {
            const QwCell *name = qw_table_cell((QwBlock *)table, 0, 0);
            CHECK(table->table.row_count == 2);
            CHECK(table->table.column_count == 2);
            CHECK(table->table.has_header == 1);
            CHECK(name != NULL && name->text != NULL &&
                  strcmp(name->text, "Name") == 0);
        }
        CHECK(figure != NULL);
        if (figure != NULL) {
            CHECK(figure->figure.image.href != NULL &&
                  strcmp(figure->figure.image.href, "#cover.png") == 0);
            CHECK(figure->figure.image.name != NULL &&
                  strcmp(figure->figure.image.name, "cover.png") == 0);
            CHECK(figure->figure.image.media_type != NULL &&
                  strcmp(figure->figure.image.media_type, "image/png") == 0);
            CHECK(figure->figure.image.alt != NULL &&
                  strstr(figure->figure.image.alt, "Cover image") != NULL);
            CHECK(figure->figure.image.data != NULL);
            CHECK(figure->figure.image.size > 0u);
        }
        CHECK(find_block(section, QW_BLOCK_PARAGRAPH, "Second chapter.") != NULL);
    }
    {
        const QwMetadata *metadata = qw_document_metadata(document);
        CHECK(metadata->title != NULL &&
              strcmp(metadata->title, "FB2 Book") == 0);
        CHECK(metadata->author != NULL &&
              strcmp(metadata->author, "Fb Author") == 0);
        CHECK(metadata->language != NULL &&
              strcmp(metadata->language, "en") == 0);
        CHECK(metadata->subject != NULL &&
              strcmp(metadata->subject, "An FB2 annotation.") == 0);
        CHECK(metadata->created != NULL &&
              strcmp(metadata->created, "2026-07-01") == 0);
    }
    {
        const QwProvenance *provenance = qw_document_provenance(document);
        CHECK(provenance->reader_id != NULL &&
              strcmp(provenance->reader_id, "fb2") == 0);
    }
    qw_document_free(document);
    qw_report_destroy(report);
}

static size_t make_utf16le(const char *ascii, unsigned char *out,
                           size_t capacity) {
    size_t length = strlen(ascii);
    size_t i;
    if (capacity < 2u + length * 2u) {
        return 0u;
    }
    out[0] = 0xFF;
    out[1] = 0xFE;
    for (i = 0; i < length; i++) {
        out[2u + i * 2u] = (unsigned char)ascii[i];
        out[3u + i * 2u] = 0u;
    }
    return 2u + length * 2u;
}

static void check_fb2_encodings(void) {
    static const unsigned char cp1251[] =
        "<?xml version=\"1.0\" encoding=\"windows-1251\"?>"
        "<FictionBook><body><section><p>"
        "\xCF\xF0\xE8\xE2\xE5\xF2"
        "</p></section></body></FictionBook>";
    static const char utf16_source[] =
        "<?xml version=\"1.0\" encoding=\"utf-16\"?>"
        "<FictionBook><body><section><p>Hello UTF-16</p></section></body>"
        "</FictionBook>";
    unsigned char utf16[512];
    size_t utf16_size = make_utf16le(utf16_source, utf16, sizeof(utf16));
    QwReport *report = qw_report_create();
    QwDocument *document;
    int status = 0;

    document = read_fb2(cp1251, sizeof(cp1251) - 1u, report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    if (document != NULL) {
        const QwFlowView *flow = qw_document_flow(document);
        CHECK(flow != NULL && flow->section_count > 0u);
        if (flow != NULL && flow->section_count > 0u) {
            CHECK(find_block(&flow->sections[0], QW_BLOCK_PARAGRAPH,
                             "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82") !=
                  NULL);
        }
    }
    qw_document_free(document);
    qw_report_destroy(report);

    report = qw_report_create();
    document = read_fb2(utf16, utf16_size, report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    if (document != NULL) {
        const QwFlowView *flow = qw_document_flow(document);
        CHECK(flow != NULL && flow->section_count > 0u);
        if (flow != NULL && flow->section_count > 0u) {
            CHECK(find_block(&flow->sections[0], QW_BLOCK_PARAGRAPH,
                             "Hello UTF-16") != NULL);
        }
    }
    qw_document_free(document);
    qw_report_destroy(report);
}

static void check_fb2_notes(void) {
    static const char fb2[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<FictionBook xmlns:xlink=\"http://www.w3.org/1999/xlink\">"
        "<body><section><p>Main text.</p>"
        "<p><a xlink:href=\"#n1\" type=\"note\">1</a></p></section></body>"
        "<body name=\"notes\"><section><p id=\"n1\">Note text.</p></section>"
        "</body></FictionBook>";
    QwReport *report = qw_report_create();
    QwDocument *document =
        read_fb2((const unsigned char *)fb2, sizeof(fb2) - 1u, report, NULL);
    CHECK(document != NULL);
    if (document != NULL) {
        const QwFlowView *flow = qw_document_flow(document);
        CHECK(flow != NULL && flow->section_count > 0u);
        if (flow != NULL && flow->section_count > 0u) {
            CHECK(find_block(&flow->sections[0], QW_BLOCK_FOOTNOTE,
                             "Note text.") != NULL);
            CHECK(find_block(&flow->sections[0], QW_BLOCK_PARAGRAPH,
                             "Main text.") != NULL);
        }
    }
    qw_document_free(document);
    qw_report_destroy(report);
}

static void check_fb2_convert(void) {
    QwConvertOptions options;
    QwBuffer output;
    QwSink sink;
    QwSource source;
    int status;

    qw_convert_options_init(&options);
    options.format_hint = "fb2";
    qw_buffer_init(&output);
    CHECK(qw_sink_memory(&output, &sink) == QW_STATUS_OK);
    CHECK(qw_source_memory(qw_fb2_fixture_simple, qw_fb2_fixture_simple_size,
                           &source) == QW_STATUS_OK);
    status = qw_convert(&source, "txt", &options, &sink, NULL);
    qw_source_close(&source);
    CHECK(qw_sink_close(&sink) == QW_STATUS_OK);
    CHECK(status == QW_STATUS_OK);
    if (output.data != NULL) {
        CHECK(strstr((const char *)output.data, "Simple FB2") != NULL);
        CHECK(strstr((const char *)output.data, "First paragraph.") != NULL);
        CHECK(strstr((const char *)output.data, "Second paragraph.") != NULL);
    }
    qw_buffer_free(&output);
}

static void check_fb2_errors(void) {
    QwReport *report = qw_report_create();
    QwDocument *document;
    int status = 0;

    document = read_fb2(qw_fb2_fixture_broken, qw_fb2_fixture_broken_size,
                        report, &status);
    CHECK(status == QW_STATUS_ERR_FORMAT);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code, "ebook/not_fb2") == 0);
    qw_document_free(document);
    qw_report_reset(report);

    document = read_fb2(qw_fb2_fixture_empty, qw_fb2_fixture_empty_size, report,
                        &status);
    CHECK(status == QW_STATUS_ERR_FORMAT);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code, "ebook/fb2_no_content") == 0);
    qw_document_free(document);
    qw_report_destroy(report);
}

static void check_fb2_determinism(void) {
    QwDocument *first;
    QwDocument *second;
    QwBuffer first_json;
    QwBuffer second_json;
    int status = 0;

    first = read_fb2(qw_fb2_fixture_basic, qw_fb2_fixture_basic_size, NULL,
                     &status);
    CHECK(status == QW_STATUS_OK);
    second = read_fb2(qw_fb2_fixture_basic, qw_fb2_fixture_basic_size, NULL,
                      &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(first != NULL && second != NULL);
    if (first != NULL && second != NULL) {
        qw_buffer_init(&first_json);
        qw_buffer_init(&second_json);
        CHECK(qw_document_serialize(first, QW_IR_FORMAT_JSON, &first_json) ==
              QW_STATUS_OK);
        CHECK(qw_document_serialize(second, QW_IR_FORMAT_JSON, &second_json) ==
              QW_STATUS_OK);
        CHECK(first_json.size == second_json.size);
        CHECK(first_json.size > 0 &&
              memcmp(first_json.data, second_json.data, first_json.size) == 0);
        qw_buffer_free(&first_json);
        qw_buffer_free(&second_json);
    }
    qw_document_free(first);
    qw_document_free(second);
}

static QwDocument *read_mobi(const unsigned char *data, size_t size,
                            const char *format, QwReport *report,
                            int *status_out) {
    QwReadOptions options;
    QwSource source;
    QwDocument *document = NULL;
    int status;

    qw_read_options_init(&options);
    options.format_hint = format;
    qw_source_memory(data, size, &source);
    status = qw_read(&source, &options, &document, report);
    qw_source_close(&source);
    if (status_out != NULL) {
        *status_out = status;
    }
    return document;
}

static void check_mobi_basic(void) {
    QwReport *report = qw_report_create();
    QwDocument *document;
    const QwSection *section;
    int status = 0;

    document = read_mobi(qw_mobi_fixture_basic, qw_mobi_fixture_basic_size,
                         "mobi", report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    if (document == NULL) {
        qw_report_destroy(report);
        return;
    }
    section = first_section(document);
    CHECK(section != NULL);
    if (section != NULL) {
        const QwBlock *title = find_block(section, QW_BLOCK_HEADING,
                                          "Mobi Title");
        const QwBlock *paragraph = find_block(section, QW_BLOCK_PARAGRAPH,
                                             "First paragraph");
        const QwBlock *quote = find_block(section, QW_BLOCK_QUOTE, "Quoted");
        const QwBlock *code = find_block(section, QW_BLOCK_CODE, "code line");
        const QwBlock *figure = find_block(section, QW_BLOCK_FIGURE, NULL);
        CHECK(title != NULL && title->heading_level == 1);
        CHECK(paragraph != NULL);
        if (paragraph != NULL) {
            size_t i;
            int bold = 0;
            int italic = 0;
            int link = 0;
            for (i = 0; i < paragraph->run_count; i++) {
                if (paragraph->runs[i].style.flags & QW_STYLE_BOLD) {
                    bold = 1;
                }
                if (paragraph->runs[i].style.flags & QW_STYLE_ITALIC) {
                    italic = 1;
                }
                if (paragraph->runs[i].href != NULL &&
                    strcmp(paragraph->runs[i].href,
                           "https://quirewise.example/mobi") == 0) {
                    link = 1;
                }
            }
            CHECK(bold);
            CHECK(italic);
            CHECK(link);
        }
        CHECK(block_kind_count(section, QW_BLOCK_LIST) == 2);
        CHECK(quote != NULL);
        CHECK(code != NULL);
        if (code != NULL && code->run_count > 0) {
            CHECK(code->runs[0].style.flags & QW_STYLE_CODE);
        }
        CHECK(figure != NULL);
        if (figure != NULL) {
            CHECK(figure->figure.image.href != NULL &&
                  strcmp(figure->figure.image.href, "image-1") == 0);
            CHECK(figure->figure.image.alt != NULL &&
                  strstr(figure->figure.image.alt, "Cover") != NULL);
        }
        CHECK(find_block(section, QW_BLOCK_HEADING, "Second Chapter") != NULL);
        CHECK(find_block(section, QW_BLOCK_PARAGRAPH, "Second chapter.") != NULL);
    }
    {
        const QwMetadata *metadata = qw_document_metadata(document);
        CHECK(metadata->title != NULL &&
              strcmp(metadata->title, "Mobi Book") == 0);
        CHECK(metadata->author != NULL &&
              strcmp(metadata->author, "Mobi Author") == 0);
        CHECK(metadata->subject != NULL &&
              strcmp(metadata->subject, "Mobi Subject") == 0);
        CHECK(metadata->language != NULL &&
              strcmp(metadata->language, "en") == 0);
    }
    {
        const QwProvenance *provenance = qw_document_provenance(document);
        CHECK(provenance->reader_id != NULL &&
              strcmp(provenance->reader_id, "mobi") == 0);
    }
    qw_document_free(document);
    qw_report_destroy(report);
}

static void check_azw3(void) {
    QwConvertOptions options;
    QwBuffer output;
    QwSink sink;
    QwSource source;
    int status;

    qw_convert_options_init(&options);
    options.format_hint = "azw3";
    qw_buffer_init(&output);
    CHECK(qw_sink_memory(&output, &sink) == QW_STATUS_OK);
    CHECK(qw_source_memory(qw_mobi_fixture_azw3, qw_mobi_fixture_azw3_size,
                           &source) == QW_STATUS_OK);
    status = qw_convert(&source, "txt", &options, &sink, NULL);
    qw_source_close(&source);
    CHECK(qw_sink_close(&sink) == QW_STATUS_OK);
    CHECK(status == QW_STATUS_OK);
    if (output.data != NULL) {
        CHECK(strstr((const char *)output.data, "AZW3 Title") != NULL);
        CHECK(strstr((const char *)output.data, "AZW3 paragraph.") != NULL);
    }
    qw_buffer_free(&output);
}

static void check_mobi_errors(void) {
    QwReport *report = qw_report_create();
    QwDocument *document;
    int status = 0;

    document = read_mobi(qw_mobi_fixture_drm, qw_mobi_fixture_drm_size, "mobi",
                         report, &status);
    CHECK(status == QW_STATUS_ERR_SECURITY);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code, "ebook/drm_protected") == 0);
    qw_document_free(document);
    qw_report_reset(report);

    document = read_mobi(qw_mobi_fixture_huffcdic,
                         qw_mobi_fixture_huffcdic_size, "mobi", report,
                         &status);
    CHECK(status == QW_STATUS_ERR_UNSUPPORTED);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code,
                 "ebook/huffcdic_unsupported") == 0);
    qw_document_free(document);
    qw_report_reset(report);

    document = read_mobi(qw_mobi_fixture_not_mobi,
                         qw_mobi_fixture_not_mobi_size, "mobi", report,
                         &status);
    CHECK(status == QW_STATUS_ERR_FORMAT);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code, "ebook/not_mobi") == 0);
    qw_document_free(document);
    qw_report_destroy(report);
}

static void check_mobi_determinism(void) {
    QwDocument *first;
    QwDocument *second;
    QwBuffer first_json;
    QwBuffer second_json;
    int status = 0;

    first = read_mobi(qw_mobi_fixture_basic, qw_mobi_fixture_basic_size, "mobi",
                      NULL, &status);
    CHECK(status == QW_STATUS_OK);
    second = read_mobi(qw_mobi_fixture_basic, qw_mobi_fixture_basic_size,
                       "mobi", NULL, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(first != NULL && second != NULL);
    if (first != NULL && second != NULL) {
        qw_buffer_init(&first_json);
        qw_buffer_init(&second_json);
        CHECK(qw_document_serialize(first, QW_IR_FORMAT_JSON, &first_json) ==
              QW_STATUS_OK);
        CHECK(qw_document_serialize(second, QW_IR_FORMAT_JSON, &second_json) ==
              QW_STATUS_OK);
        CHECK(first_json.size == second_json.size);
        CHECK(first_json.size > 0 &&
              memcmp(first_json.data, second_json.data, first_json.size) == 0);
        qw_buffer_free(&first_json);
        qw_buffer_free(&second_json);
    }
    qw_document_free(first);
    qw_document_free(second);
}

static QwDocument *read_with_repair(const unsigned char *data, size_t size,
                                    const char *hint, QwRepairLevel level,
                                    QwReport *report, int *status_out) {
    QwReadOptions options;
    QwSource source;
    QwDocument *document = NULL;
    int status;
    qw_read_options_init(&options);
    options.format_hint = hint;
    options.repair_level = level;
    qw_source_memory(data, size, &source);
    status = qw_read(&source, &options, &document, report);
    qw_source_close(&source);
    if (status_out != NULL) {
        *status_out = status;
    }
    return document;
}

static int document_text_contains(const QwDocument *document,
                                  const char *needle) {
    const QwFlowView *flow = qw_document_flow(document);
    size_t section_index;
    if (flow == NULL) {
        return 0;
    }
    for (section_index = 0; section_index < flow->section_count;
         section_index++) {
        const QwSection *section = &flow->sections[section_index];
        size_t i;
        for (i = 0; i < section->block_count; i++) {
            const QwBlock *block = &section->blocks[i];
            size_t r;
            for (r = 0; r < block->run_count; r++) {
                if (block->runs[r].text != NULL &&
                    strstr(block->runs[r].text, needle) != NULL) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static void check_kf8_gate(void) {
    size_t size = qw_mobi_fixture_azw3_size + 8u;
    unsigned char *data = (unsigned char *)malloc(size);
    QwReport *report = qw_report_create();
    QwDocument *document;
    int status = 0;
    CHECK(data != NULL);
    if (data == NULL) {
        qw_report_destroy(report);
        return;
    }
    memcpy(data, qw_mobi_fixture_azw3, qw_mobi_fixture_azw3_size);
    memcpy(data + qw_mobi_fixture_azw3_size, "BOUNDARY", 8);
    document = read_with_repair(data, size, "azw3", QW_REPAIR_NONE, report,
                                &status);
    CHECK(status == QW_STATUS_ERR_UNSUPPORTED);
    CHECK(document == NULL);
    CHECK(qw_report_error(report) != NULL &&
          strcmp(qw_report_error(report)->code, "ebook/kf8_unsupported") == 0);
    qw_document_free(document);
    qw_report_destroy(report);
    free(data);
}

static void check_repair(void) {
    QwReport *report = qw_report_create();
    QwDocument *document;
    int status = 0;

    document = read_with_repair(qw_fb2_fixture_broken,
                                qw_fb2_fixture_broken_size, "fb2",
                                QW_REPAIR_R1, report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    CHECK(qw_report_repair_action_count(report) >= 1);
    if (document != NULL) {
        CHECK(document_text_contains(document, "Nope."));
        qw_document_free(document);
    }
    qw_report_destroy(report);

    report = qw_report_create();
    document = read_with_repair(qw_epub_fixture_broken_chapter,
                                qw_epub_fixture_broken_chapter_size, "epub",
                                QW_REPAIR_R2, report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    CHECK(qw_report_repair_action_count(report) >= 1);
    if (document != NULL) {
        CHECK(document_text_contains(document, "Chapter One"));
        qw_document_free(document);
    }
    qw_report_destroy(report);

    report = qw_report_create();
    document = read_with_repair(qw_mobi_fixture_header_damaged,
                                qw_mobi_fixture_header_damaged_size, "mobi",
                                QW_REPAIR_R1, report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    CHECK(qw_report_repair_action_count(report) >= 1);
    if (document != NULL) {
        CHECK(document_text_contains(document, "Mobi Title"));
        qw_document_free(document);
    }
    qw_report_destroy(report);

    report = qw_report_create();
    document = read_with_repair(qw_mobi_fixture_header_damaged_azw3,
                                qw_mobi_fixture_header_damaged_azw3_size,
                                "azw3", QW_REPAIR_R1, report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    CHECK(qw_report_repair_action_count(report) >= 1);
    if (document != NULL) {
        CHECK(document_text_contains(document, "AZW3 Title"));
        qw_document_free(document);
    }
    qw_report_destroy(report);

    report = qw_report_create();
    document = read_with_repair(qw_mobi_fixture_broken_table,
                                qw_mobi_fixture_broken_table_size, "mobi",
                                QW_REPAIR_R2, report, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(document != NULL);
    CHECK(qw_report_repair_action_count(report) >= 1);
    if (document != NULL) {
        CHECK(qw_document_flow(document) != NULL &&
              qw_document_flow(document)->section_count > 0);
        qw_document_free(document);
    }
    qw_report_destroy(report);

    report = qw_report_create();
    document = read_with_repair(qw_mobi_fixture_not_mobi,
                                qw_mobi_fixture_not_mobi_size, "mobi",
                                QW_REPAIR_R1, report, &status);
    CHECK(status != QW_STATUS_OK);
    CHECK(document == NULL);
    qw_document_free(document);
    qw_report_destroy(report);
}

int main(void) {
    check_registry();
    check_epub_notes(0);
    check_epub_notes(1);
    check_basic();
    check_convert();
    check_errors();
    check_determinism();
    check_garbage();
    check_fb2_basic();
    check_fb2_encodings();
    check_fb2_notes();
    check_fb2_convert();
    check_fb2_errors();
    check_fb2_determinism();
    check_mobi_basic();
    check_azw3();
    check_mobi_errors();
    check_mobi_determinism();
    check_kf8_gate();
    check_repair();
    if (g_failures != 0) {
        fprintf(stderr, "%d ebook check(s) failed\n", g_failures);
        return 1;
    }
    printf("quirewise_ebook: all checks passed\n");
    return 0;
}
