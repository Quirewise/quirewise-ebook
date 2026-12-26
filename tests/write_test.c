/* EPUB and MOBI/AZW3 writer round-trip tests over a hand-built Flow document. */

#include <stdio.h>
#include <string.h>

#include "quirewise/core/core.h"
#include "quirewise/core/zip.h"
#include "quirewise/ebook/ebook.h"

static int g_failures;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            g_failures++;                                                       \
        }                                                                       \
    } while (0)

static const unsigned char PNG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A,
                                     '\n'};

static QwRun *add_run(QwDocumentBuilder *builder, QwBlock *block,
                      const char *text) {
    QwRun *run = qw_block_add_run(block);
    if (run != NULL) {
        run->text = qw_arena_strdup(qw_document_builder_arena(builder), text);
    }
    return run;
}

static QwDocument *build_document(void) {
    QwError error;
    QwDocumentBuilder *builder;
    QwDocument *document;
    QwMetadata *metadata;
    QwSection *section;
    QwBlock *block;
    QwRun *run;
    QwImage image;

    qw_error_clear(&error);
    builder = qw_document_builder_create(&error);
    if (builder == NULL) {
        return NULL;
    }
    qw_document_builder_set_fingerprint(builder, "sha256:source",
                                        "sha256:options");
    qw_document_builder_set_source(builder, "epub", 4096, "test.epub");
    qw_document_builder_set_provenance(builder, "epub", "1", "sha256:options",
                                       0.9, 1);
    metadata = qw_document_builder_metadata(builder);
    metadata->title = qw_arena_strdup(qw_document_builder_arena(builder),
                                      "Writer Book");
    metadata->author = qw_arena_strdup(qw_document_builder_arena(builder),
                                       "Tester");
    metadata->subject = qw_arena_strdup(qw_document_builder_arena(builder),
                                        "Writer subject");
    metadata->language = qw_arena_strdup(qw_document_builder_arena(builder),
                                         "en");
    metadata->created = qw_arena_strdup(qw_document_builder_arena(builder),
                                        "2026-07-01");
    metadata->producer = qw_arena_strdup(qw_document_builder_arena(builder),
                                         "Quirewise Test");
    metadata->creator = qw_arena_strdup(qw_document_builder_arena(builder),
                                        "Writer Tool");

    section = qw_builder_add_flow_section(builder);
    block = qw_flow_section_add_block(section, QW_BLOCK_HEADING);
    block->heading_level = 1;
    add_run(builder, block, "Writer Book");

    block = qw_flow_section_add_block(section, QW_BLOCK_PARAGRAPH);
    add_run(builder, block, "Plain ");
    run = add_run(builder, block, "bold");
    run->style.flags = QW_STYLE_BOLD;
    add_run(builder, block, " ");
    run = add_run(builder, block, "italic");
    run->style.flags = QW_STYLE_ITALIC;
    add_run(builder, block, " ");
    run = add_run(builder, block, "link");
    run->href = qw_arena_strdup(qw_document_builder_arena(builder),
                                "https://quirewise.example/ebook");

    block = qw_flow_section_add_block(section, QW_BLOCK_LIST);
    block->list.kind = QW_LIST_UNORDERED;
    block->list.level = 1;
    add_run(builder, block, "Item one");

    block = qw_flow_section_add_block(section, QW_BLOCK_LIST);
    block->list.kind = QW_LIST_ORDERED;
    block->list.level = 2;
    block->list.ordinal = 1;
    run = add_run(builder, block, "Nested item");
    run->style.flags = QW_STYLE_BOLD;
    run->href = qw_arena_strdup(qw_document_builder_arena(builder),
                                "https://quirewise.example/nested");

    block = qw_flow_section_add_block(section, QW_BLOCK_TABLE);
    CHECK(qw_block_init_table(block, 2, 2, 1) == QW_STATUS_OK);
    qw_table_cell(block, 0, 0)->text =
        qw_arena_strdup(qw_document_builder_arena(builder), "A");
    qw_table_cell(block, 0, 1)->text =
        qw_arena_strdup(qw_document_builder_arena(builder), "B");
    qw_table_cell(block, 1, 0)->text =
        qw_arena_strdup(qw_document_builder_arena(builder), "1");
    qw_table_cell(block, 1, 1)->text =
        qw_arena_strdup(qw_document_builder_arena(builder), "2");

    block = qw_flow_section_add_block(section, QW_BLOCK_CODE);
    block->language =
        qw_arena_strdup(qw_document_builder_arena(builder), "c");
    add_run(builder, block, "int main(void);");

    block = qw_flow_section_add_block(section, QW_BLOCK_QUOTE);
    add_run(builder, block, "Quoted text.");

    block = qw_flow_section_add_block(section, QW_BLOCK_FIGURE);
    memset(&image, 0, sizeof(image));
    image.href = qw_arena_strdup(qw_document_builder_arena(builder),
                                 "media/image1.png");
    image.alt = qw_arena_strdup(qw_document_builder_arena(builder), "Pic");
    image.media_type =
        qw_arena_strdup(qw_document_builder_arena(builder), "image/png");
    image.data = PNG;
    image.size = sizeof(PNG);
    image.pixel_width = 2;
    image.pixel_height = 2;
    CHECK(qw_block_set_figure(block, &image, "Caption") == QW_STATUS_OK);

    block = qw_flow_section_add_block(section, QW_BLOCK_PAGE_BREAK);
    block = qw_flow_section_add_block(section, QW_BLOCK_PARAGRAPH);
    add_run(builder, block, "After the break.");

    document = qw_document_builder_finish(builder, &error);
    return document;
}

static QwBuffer write_target(const QwDocument *document, const char *target,
                             int *status_out) {
    QwBuffer output;
    QwSink sink;
    QwWriteOptions options;
    int status;
    qw_buffer_init(&output);
    qw_write_options_init(&options);
    if (qw_sink_memory(&output, &sink) != QW_STATUS_OK) {
        status = QW_STATUS_ERR_IO;
    } else {
        status = qw_write(document, target, &options, &sink, NULL);
        qw_sink_close(&sink);
    }
    if (status_out != NULL) {
        *status_out = status;
    }
    return output;
}

static QwDocument *read_target(const QwBuffer *input, const char *hint,
                               int *status_out) {
    QwReadOptions options;
    QwSource source;
    QwDocument *document = NULL;
    int status;
    qw_read_options_init(&options);
    options.format_hint = hint;
    if (qw_source_memory(input->data, input->size, &source) != QW_STATUS_OK) {
        return NULL;
    }
    status = qw_read(&source, &options, &document, NULL);
    qw_source_close(&source);
    if (status_out != NULL) {
        *status_out = status;
    }
    return document;
}

static int collect_text(const QwSection *section, char *buffer,
                        size_t capacity) {
    size_t used = 0;
    size_t i;
    buffer[0] = '\0';
    for (i = 0; i < section->block_count; i++) {
        const QwBlock *block = &section->blocks[i];
        size_t r;
        for (r = 0; r < block->run_count; r++) {
            const char *text = block->runs[r].text;
            size_t length = text != NULL ? strlen(text) : 0;
            if (used + length + 1u >= capacity) {
                return 0;
            }
            if (length > 0) {
                memcpy(buffer + used, text, length);
                used += length;
                buffer[used] = '\0';
            }
        }
    }
    return 1;
}

static void check_epub(const QwDocument *original) {
    QwBuffer first;
    QwBuffer second;
    QwDocument *parsed;
    int status = 0;
    const QwSection *section;
    char text[4096];
    first = write_target(original, "epub", &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(first.size > 0);
    second = write_target(original, "epub", &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(first.size == second.size);
    CHECK(first.size == 0 || memcmp(first.data, second.data, first.size) == 0);
    {
        QwArena *arena = qw_arena_create(4096);
        QwError error;
        QwZip *zip;
        const QwZipEntry *entry;
        QwBuffer member;
        qw_error_clear(&error);
        CHECK(arena != NULL);
        zip = arena != NULL
                  ? qw_zip_open(arena, first.data, first.size, NULL, &error)
                  : NULL;
        CHECK(zip != NULL);
        if (zip != NULL) {
            CHECK(qw_zip_find(zip, "OEBPS/cover.xhtml") != NULL);
            entry = qw_zip_find(zip, "OEBPS/nav.xhtml");
            CHECK(entry != NULL);
            if (entry != NULL) {
                qw_buffer_init(&member);
                CHECK(qw_zip_read(zip, entry, &member, &error) == QW_STATUS_OK);
                qw_buffer_terminate(&member);
                CHECK(strstr((const char *)member.data,
                             "chapter1.xhtml#sec-1") != NULL);
                CHECK(strstr((const char *)member.data, "Writer Book") != NULL);
                qw_buffer_free(&member);
            }
            entry = qw_zip_find(zip, "OEBPS/content.opf");
            CHECK(entry != NULL);
            if (entry != NULL) {
                qw_buffer_init(&member);
                CHECK(qw_zip_read(zip, entry, &member, &error) == QW_STATUS_OK);
                qw_buffer_terminate(&member);
                CHECK(strstr((const char *)member.data,
                             "properties=\"cover-image\"") != NULL);
                CHECK(strstr((const char *)member.data,
                             "idref=\"cover-page\"") != NULL);
                qw_buffer_free(&member);
            }
        }
        qw_zip_close(zip);
        qw_arena_destroy(arena);
    }
    parsed = read_target(&first, "epub", &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(parsed != NULL);
    if (parsed != NULL) {
        section = qw_document_flow(parsed) != NULL
                      ? &qw_document_flow(parsed)->sections[0]
                      : NULL;
        CHECK(section != NULL);
        if (section != NULL) {
            size_t i;
            int heading = 0;
            int bold = 0;
            int italic = 0;
            int link = 0;
            int lists = 0;
            int table = 0;
            int figure = 0;
            for (i = 0; i < section->block_count; i++) {
                const QwBlock *block = &section->blocks[i];
                size_t r;
                if (block->kind == QW_BLOCK_HEADING &&
                    block->heading_level == 1 && block->run_count > 0 &&
                    strcmp(block->runs[0].text, "Writer Book") == 0) {
                    heading = 1;
                }
                if (block->kind == QW_BLOCK_PARAGRAPH) {
                    for (r = 0; r < block->run_count; r++) {
                        if (block->runs[r].text != NULL &&
                            strcmp(block->runs[r].text, "bold") == 0 &&
                            (block->runs[r].style.flags & QW_STYLE_BOLD)) {
                            bold = 1;
                        }
                        if (block->runs[r].text != NULL &&
                            strcmp(block->runs[r].text, "italic") == 0 &&
                            (block->runs[r].style.flags & QW_STYLE_ITALIC)) {
                            italic = 1;
                        }
                        if (block->runs[r].text != NULL &&
                            strcmp(block->runs[r].text, "link") == 0 &&
                            block->runs[r].href != NULL &&
                            strcmp(block->runs[r].href,
                                   "https://quirewise.example/ebook") == 0) {
                            link = 1;
                        }
                    }
                }
                if (block->kind == QW_BLOCK_LIST) {
                    CHECK(block->run_count == 1);
                    if (block->run_count && lists == 0) {
                        CHECK(block->list.level == 1 && block->list.kind == QW_LIST_UNORDERED);
                        CHECK(!strcmp(block->runs[0].text, "Item one"));
                    } else if (block->run_count && lists == 1) {
                        CHECK(block->list.level == 2 && block->list.kind == QW_LIST_ORDERED);
                        CHECK(!strcmp(block->runs[0].text, "Nested item"));
                        CHECK(block->runs[0].style.flags & QW_STYLE_BOLD);
                        CHECK(block->runs[0].href &&
                              !strcmp(block->runs[0].href, "https://quirewise.example/nested"));
                    }
                    lists++;
                }
                if (block->kind == QW_BLOCK_TABLE &&
                    block->table.row_count == 2 &&
                    block->table.column_count == 2) {
                    table = 1;
                }
                if (block->kind == QW_BLOCK_FIGURE &&
                    block->figure.image.href != NULL &&
                    strstr(block->figure.image.href, "images/image1.png") !=
                        NULL &&
                    block->figure.image.alt != NULL &&
                    strcmp(block->figure.image.alt, "Pic") == 0) {
                    figure = 1;
                }
            }
            CHECK(heading);
            CHECK(bold);
            CHECK(italic);
            CHECK(link);
            CHECK(lists >= 2);
            CHECK(table);
            CHECK(figure);
            CHECK(collect_text(section, text, sizeof(text)));
            CHECK(strstr(text, "Nested item") != NULL);
            CHECK(strstr(text, "Quoted text.") != NULL);
            CHECK(strstr(text, "int main(void);") != NULL);
        }
        {
            const QwMetadata *metadata = qw_document_metadata(parsed);
            CHECK(metadata->title != NULL &&
                  strcmp(metadata->title, "Writer Book") == 0);
            CHECK(metadata->author != NULL &&
                  strcmp(metadata->author, "Tester") == 0);
            CHECK(metadata->language != NULL &&
                  strcmp(metadata->language, "en") == 0);
        }
        qw_document_free(parsed);
    }
    qw_buffer_free(&first);
    qw_buffer_free(&second);
}

static int buffer_contains(const QwBuffer *buffer, const char *needle) {
    size_t length = strlen(needle);
    size_t i;
    if (length == 0u || buffer->size < length) {
        return 0;
    }
    for (i = 0u; i + length <= buffer->size; i++) {
        if (memcmp(buffer->data + i, needle, length) == 0) {
            return 1;
        }
    }
    return 0;
}

static void check_mobi(const QwDocument *original, const char *target) {
    QwBuffer first;
    QwBuffer second;
    QwDocument *parsed;
    int status = 0;
    const QwSection *section;
    char text[4096];
    const char *hint = strcmp(target, "azw3") == 0 ? "azw3" : "mobi";
    first = write_target(original, target, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(first.size > 0);
    second = write_target(original, target, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(first.size == second.size);
    CHECK(first.size == 0 || memcmp(first.data, second.data, first.size) == 0);
    CHECK(buffer_contains(&first, "<guide>"));
    CHECK(buffer_contains(&first, "<a filepos=\"00000"));
    parsed = read_target(&first, hint, &status);
    CHECK(status == QW_STATUS_OK);
    CHECK(parsed != NULL);
    if (parsed != NULL) {
        section = qw_document_flow(parsed) != NULL
                      ? &qw_document_flow(parsed)->sections[0]
                      : NULL;
        CHECK(section != NULL);
        if (section != NULL) {
            size_t i;
            int heading = 0;
            int bold = 0;
            int link = 0;
            int lists = 0;
            int picture = 0;
            for (i = 0; i < section->block_count; i++) {
                const QwBlock *block = &section->blocks[i];
                size_t r;
                if (block->kind == QW_BLOCK_HEADING &&
                    block->run_count > 0 &&
                    strcmp(block->runs[0].text, "Writer Book") == 0) {
                    heading = 1;
                }
                if (block->kind == QW_BLOCK_FIGURE &&
                    block->figure.image.alt != NULL &&
                    strstr(block->figure.image.alt, "Pic") != NULL &&
                    block->figure.image.data != NULL &&
                    block->figure.image.size > 0u) {
                    picture = 1;
                }
                if (block->kind == QW_BLOCK_LIST &&
                    block->run_count > 0 &&
                    (strcmp(block->runs[0].text, "Item one") == 0 ||
                     strcmp(block->runs[0].text, "Nested item") == 0)) {
                    lists++;
                }
                for (r = 0; r < block->run_count; r++) {
                    if (block->runs[r].text != NULL &&
                        strcmp(block->runs[r].text, "bold") == 0 &&
                        (block->runs[r].style.flags & QW_STYLE_BOLD)) {
                        bold = 1;
                    }
                    if (block->runs[r].text != NULL &&
                        strcmp(block->runs[r].text, "link") == 0 &&
                        block->runs[r].href != NULL &&
                        strcmp(block->runs[r].href,
                               "https://quirewise.example/ebook") == 0) {
                        link = 1;
                    }
                }
            }
            CHECK(heading);
            CHECK(bold);
            CHECK(link);
            CHECK(lists == 2);
            CHECK(collect_text(section, text, sizeof(text)));
            CHECK(strstr(text, "Quoted text.") != NULL);
            CHECK(strstr(text, "int main(void);") != NULL);
            CHECK(picture);
            CHECK(strstr(text, "Pic") != NULL || picture);
        }
        {
            const QwMetadata *metadata = qw_document_metadata(parsed);
            CHECK(metadata->title != NULL &&
                  strcmp(metadata->title, "Writer Book") == 0);
            CHECK(metadata->author != NULL &&
                  strcmp(metadata->author, "Tester") == 0);
            CHECK(metadata->created != NULL &&
                  strcmp(metadata->created, "2026-07-01") == 0);
            CHECK(metadata->producer != NULL &&
                  strcmp(metadata->producer, "Quirewise Test") == 0);
            CHECK(metadata->creator != NULL &&
                  strcmp(metadata->creator, "Writer Tool") == 0);
        }
        qw_document_free(parsed);
    }
    qw_buffer_free(&first);
    qw_buffer_free(&second);
}

int main(void) {
    QwError error;
    QwDocument *document;

    qw_error_clear(&error);
    CHECK(quirewise_ebook_register_all(&error) == QW_STATUS_OK);
    document = build_document();
    CHECK(document != NULL);
    if (document != NULL) {
        check_epub(document);
        check_mobi(document, "mobi");
        check_mobi(document, "azw3");
        qw_document_free(document);
    }
    if (g_failures != 0) {
        fprintf(stderr, "%d ebook writer check(s) failed\n", g_failures);
        return 1;
    }
    printf("quirewise_ebook_write: all checks passed\n");
    return 0;
}
