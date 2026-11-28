#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "quirewise/ebook/ebook.h"
#include "ebook_internal.h"

/*
 * MOBI/AZW3 writer: projects the Flow view to a PalmDB/MOBI package.
 *
 * The HTML fragment is the same shape the readers accept (headings, paragraphs,
 * lists, tables, pre, blockquote, inline styles/links). Text records are stored
 * uncompressed (PalmDOC compression 1) with EXTH metadata; MOBI header version 6
 * is used for `mobi` and version 8 for `azw3`. Output is deterministic: fixed
 * record order, no timestamps, no random ids.
 */

typedef struct QwMobiHeading {
    size_t offset;
    int level;
    char *text;
} QwMobiHeading;

typedef struct QwMobiWriter {
    QwArena *arena;
    QwReport *report;
    QwBuffer html;
    QwBuffer images;
    size_t image_count;
    QwMobiHeading *headings;
    size_t heading_count;
} QwMobiWriter;

static void qw_mw_be32(unsigned char *out, uint32_t value);
static const char *qw_mw_image_media(const unsigned char *data, size_t size);

/* -------------------------------------------------------------- output --- */

static int qw_mw_puts(QwBuffer *out, const char *text) {
    return qw_buffer_append(out, text, strlen(text));
}

static int qw_mw_printf(QwBuffer *out, const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return qw_mw_puts(out, buffer);
}

static int qw_mw_escape(QwBuffer *out, const char *text) {
    const char *cursor;
    if (text == NULL) {
        return QW_STATUS_OK;
    }
    for (cursor = text; *cursor != '\0'; cursor++) {
        const char *replacement = NULL;
        switch (*cursor) {
        case '&': replacement = "&amp;"; break;
        case '<': replacement = "&lt;"; break;
        case '>': replacement = "&gt;"; break;
        case '"': replacement = "&quot;"; break;
        default: break;
        }
        if (replacement != NULL) {
            if (qw_mw_puts(out, replacement) != QW_STATUS_OK) {
                return QW_STATUS_ERR_OUT_OF_MEMORY;
            }
        } else if (qw_buffer_append(out, cursor, 1) != QW_STATUS_OK) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
    }
    return QW_STATUS_OK;
}

/* ---------------------------------------------------------------- runs --- */

static int qw_mw_run(QwBuffer *out, const QwRun *run) {
    uint32_t flags = run->style.flags;
    int has_href = run->href != NULL && run->href[0] != '\0';
    if (has_href) {
        qw_mw_puts(out, "<a href=\"");
        qw_mw_escape(out, run->href);
        qw_mw_puts(out, "\">");
    }
    if (flags & QW_STYLE_BOLD) {
        qw_mw_puts(out, "<b>");
    }
    if (flags & QW_STYLE_ITALIC) {
        qw_mw_puts(out, "<i>");
    }
    if (flags & QW_STYLE_UNDERLINE) {
        qw_mw_puts(out, "<u>");
    }
    if (flags & QW_STYLE_STRIKETHROUGH) {
        qw_mw_puts(out, "<s>");
    }
    if (flags & QW_STYLE_CODE) {
        qw_mw_puts(out, "<code>");
    }
    if (flags & QW_STYLE_SUBSCRIPT) {
        qw_mw_puts(out, "<sub>");
    }
    if (flags & QW_STYLE_SUPERSCRIPT) {
        qw_mw_puts(out, "<sup>");
    }
    qw_mw_escape(out, run->text);
    if (flags & QW_STYLE_SUPERSCRIPT) {
        qw_mw_puts(out, "</sup>");
    }
    if (flags & QW_STYLE_SUBSCRIPT) {
        qw_mw_puts(out, "</sub>");
    }
    if (flags & QW_STYLE_CODE) {
        qw_mw_puts(out, "</code>");
    }
    if (flags & QW_STYLE_STRIKETHROUGH) {
        qw_mw_puts(out, "</s>");
    }
    if (flags & QW_STYLE_UNDERLINE) {
        qw_mw_puts(out, "</u>");
    }
    if (flags & QW_STYLE_ITALIC) {
        qw_mw_puts(out, "</i>");
    }
    if (flags & QW_STYLE_BOLD) {
        qw_mw_puts(out, "</b>");
    }
    if (has_href) {
        qw_mw_puts(out, "</a>");
    }
    return QW_STATUS_OK;
}

static int qw_mw_runs(QwBuffer *out, const QwRun *runs, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (qw_mw_run(out, &runs[i]) != QW_STATUS_OK) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
    }
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- blocks --- */

static int qw_mw_add_heading(QwMobiWriter *writer, int level,
                             const QwBlock *block) {
    QwMobiHeading *grown;
    QwBuffer text;
    size_t i;
    qw_buffer_init(&text);
    for (i = 0; i < block->run_count; i++) {
        if (block->runs[i].text != NULL) {
            qw_buffer_append(&text, block->runs[i].text,
                             strlen(block->runs[i].text));
        }
    }
    if (qw_buffer_terminate(&text) != QW_STATUS_OK) {
        qw_buffer_free(&text);
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    grown = (QwMobiHeading *)qw_arena_alloc(
        writer->arena, (writer->heading_count + 1u) * sizeof(QwMobiHeading),
        sizeof(void *));
    if (grown == NULL) {
        qw_buffer_free(&text);
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    if (writer->headings != NULL && writer->heading_count > 0) {
        memcpy(grown, writer->headings,
               writer->heading_count * sizeof(QwMobiHeading));
    }
    grown[writer->heading_count].offset = writer->html.size;
    grown[writer->heading_count].level = level;
    grown[writer->heading_count].text =
        qw_arena_strdup(writer->arena, (const char *)text.data);
    writer->headings = grown;
    writer->heading_count++;
    qw_buffer_free(&text);
    return QW_STATUS_OK;
}

static int qw_mw_block(QwMobiWriter *writer, const QwBlock *block) {
    QwBuffer *out = &writer->html;
    switch (block->kind) {
    case QW_BLOCK_HEADING: {
        int level = block->heading_level;
        if (level < 1) {
            level = 1;
        }
        if (level > 6) {
            level = 6;
        }
        if (qw_mw_add_heading(writer, level, block) != QW_STATUS_OK) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        qw_mw_printf(out, "<h%d>", level);
        qw_mw_runs(out, block->runs, block->run_count);
        qw_mw_printf(out, "</h%d>\n", level);
        break;
    }
    case QW_BLOCK_PARAGRAPH:
        qw_mw_puts(out, "<p>");
        qw_mw_runs(out, block->runs, block->run_count);
        qw_mw_puts(out, "</p>\n");
        break;
    case QW_BLOCK_LIST: {
        const char *tag = block->list.kind == QW_LIST_ORDERED ? "ol" : "ul";
        qw_mw_printf(out, "<%s><li>", tag);
        qw_mw_runs(out, block->runs, block->run_count);
        qw_mw_printf(out, "</li></%s>\n", tag);
        break;
    }
    case QW_BLOCK_TABLE: {
        size_t row;
        qw_mw_puts(out, "<table>\n");
        for (row = 0; row < block->table.row_count; row++) {
            size_t cell_index;
            qw_mw_puts(out, "<tr>");
            for (cell_index = 0; cell_index < block->table.cell_count;
                 cell_index++) {
                const QwCell *cell = &block->table.cells[cell_index];
                if (cell->row != row) {
                    continue;
                }
                qw_mw_puts(out,
                           block->table.has_header && row == 0 ? "<th>" : "<td>");
                if (cell->run_count > 0) {
                    qw_mw_runs(out, cell->runs, cell->run_count);
                } else {
                    qw_mw_escape(out, cell->text);
                }
                qw_mw_puts(out,
                           block->table.has_header && row == 0 ? "</th>" : "</td>");
            }
            qw_mw_puts(out, "</tr>\n");
        }
        qw_mw_puts(out, "</table>\n");
        break;
    }
    case QW_BLOCK_CODE:
        qw_mw_puts(out, "<pre>");
        qw_mw_runs(out, block->runs, block->run_count);
        qw_mw_puts(out, "</pre>\n");
        break;
    case QW_BLOCK_QUOTE:
        qw_mw_puts(out, "<blockquote>");
        qw_mw_runs(out, block->runs, block->run_count);
        qw_mw_puts(out, "</blockquote>\n");
        break;
    case QW_BLOCK_FIGURE: {
        const QwImage *figure = &block->figure.image;
        const char *alt_text = figure->alt != NULL ? figure->alt : figure->href;
        if (figure->data != NULL && figure->size >= 4u &&
            qw_mw_image_media(figure->data, figure->size) != NULL) {
            unsigned char record_header[12];
            memset(record_header, 0, sizeof(record_header));
            qw_mw_be32(record_header + 4, (uint32_t)figure->size);
            qw_buffer_append(&writer->images, record_header,
                             sizeof(record_header));
            qw_buffer_append(&writer->images, figure->data, figure->size);
            writer->image_count++;
            qw_mw_printf(out, "<p><img recindex=\"%05zu\" alt=\"",
                         writer->image_count);
            qw_mw_escape(out, alt_text != NULL ? alt_text : "");
            qw_mw_puts(out, "\"/></p>\n");
        } else {
            if (writer->report != NULL) {
                qw_report_add_warning(
                    writer->report, "ebook/image_not_embedded",
                    "the figure has no embeddable image bytes; the alt text was written",
                    figure->href);
            }
            qw_mw_puts(out, "<p>");
            qw_mw_escape(out, alt_text != NULL ? alt_text : "");
            qw_mw_puts(out, "</p>\n");
        }
        break;
    }
    case QW_BLOCK_FOOTNOTE:
        qw_mw_puts(out, "<p class=\"footnote\">");
        qw_mw_runs(out, block->runs, block->run_count);
        qw_mw_puts(out, "</p>\n");
        break;
    case QW_BLOCK_HR:
        qw_mw_puts(out, "<hr/>\n");
        break;
    case QW_BLOCK_PAGE_BREAK:
        qw_mw_puts(out, "<mbp:pagebreak/>\n");
        break;
    default:
        break;
    }
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- record --- */

static void qw_mw_be16(unsigned char *out, uint16_t value) {
    out[0] = (unsigned char)(value >> 8);
    out[1] = (unsigned char)(value & 0xFFu);
}

static void qw_mw_be32(unsigned char *out, uint32_t value) {
    out[0] = (unsigned char)(value >> 24);
    out[1] = (unsigned char)((value >> 16) & 0xFFu);
    out[2] = (unsigned char)((value >> 8) & 0xFFu);
    out[3] = (unsigned char)(value & 0xFFu);
}

static uint32_t qw_mw_read_be32(const unsigned char *in) {
    return ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8) | (uint32_t)in[3];
}

static const char *qw_mw_image_media(const unsigned char *data, size_t size) {
    if (data == NULL) {
        return NULL;
    }
    if (size >= 3u && data[0] == 0xFFu && data[1] == 0xD8u &&
        data[2] == 0xFFu) {
        return "image/jpeg";
    }
    if (size >= 8u && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0) {
        return "image/png";
    }
    if (size >= 6u &&
        (memcmp(data, "GIF87a", 6) == 0 || memcmp(data, "GIF89a", 6) == 0)) {
        return "image/gif";
    }
    if (size >= 2u && data[0] == 'B' && data[1] == 'M') {
        return "image/bmp";
    }
    return NULL;
}

static uint32_t qw_mw_language_code(const char *language) {
    if (language == NULL) {
        return 1033u;
    }
    if (strcmp(language, "fr") == 0) {
        return 1036u;
    }
    if (strcmp(language, "de") == 0) {
        return 1031u;
    }
    if (strcmp(language, "es") == 0) {
        return 1034u;
    }
    if (strcmp(language, "it") == 0) {
        return 1040u;
    }
    if (strcmp(language, "ja") == 0) {
        return 1041u;
    }
    if (strcmp(language, "zh") == 0) {
        return 2052u;
    }
    if (strcmp(language, "ru") == 0) {
        return 1049u;
    }
    return 1033u;
}

static QwBuffer qw_mw_exth(const QwMetadata *metadata, int has_cover) {
    QwBuffer exth;
    QwBuffer records;
    unsigned count = 0;
    qw_buffer_init(&exth);
    qw_buffer_init(&records);
    if (metadata != NULL) {
        static const struct {
            uint32_t type;
            const char *value;
        } strings[] = {
            {503u, NULL}, /* title */
            {100u, NULL}, /* author */
            {504u, NULL}, /* subject */
            {106u, NULL}, /* created */
            {101u, NULL}, /* publisher (taken from producer) */
            {108u, NULL}, /* contributor (taken from creator) */
        };
        const char *values[6];
        size_t i;
        values[0] = metadata->title;
        values[1] = metadata->author;
        values[2] = metadata->subject;
        values[3] = metadata->created;
        values[4] = metadata->producer;
        values[5] = metadata->creator;
        for (i = 0; i < 6; i++) {
            unsigned char header[8];
            size_t length;
            if (values[i] == NULL || values[i][0] == '\0') {
                continue;
            }
            length = strlen(values[i]);
            qw_mw_be32(header, strings[i].type);
            qw_mw_be32(header + 4, (uint32_t)(length + 8u));
            qw_buffer_append(&records, header, 8);
            qw_buffer_append(&records, values[i], length);
            count++;
        }
        {
            unsigned char language[12];
            qw_mw_be32(language, 524u);
            qw_mw_be32(language + 4, 12u);
            qw_mw_be32(language + 8,
                       qw_mw_language_code(metadata->language));
            qw_buffer_append(&records, language, sizeof(language));
            count++;
        }
        if (has_cover) {
            unsigned char cover[12];
            unsigned char thumb[12];
            unsigned char fake_cover[12];
            qw_mw_be32(cover, 201u); /* cover offset, relative to the first image */
            qw_mw_be32(cover + 4, 12u);
            qw_mw_be32(cover + 8, 0u);
            qw_buffer_append(&records, cover, sizeof(cover));
            count++;
            qw_mw_be32(thumb, 202u); /* thumbnail offset, same image */
            qw_mw_be32(thumb + 4, 12u);
            qw_mw_be32(thumb + 8, 0u);
            qw_buffer_append(&records, thumb, sizeof(thumb));
            count++;
            qw_mw_be32(fake_cover, 203u); /* 0 = has a real cover */
            qw_mw_be32(fake_cover + 4, 12u);
            qw_mw_be32(fake_cover + 8, 0u);
            qw_buffer_append(&records, fake_cover, sizeof(fake_cover));
            count++;
        }
    }
    {
        unsigned char header[12];
        memcpy(header, "EXTH", 4);
        qw_mw_be32(header + 4, (uint32_t)(records.size + 12u));
        qw_mw_be32(header + 8, count);
        qw_buffer_append(&exth, header, sizeof(header));
        if (records.size > 0) {
            qw_buffer_append(&exth, records.data, records.size);
        }
    }
    qw_buffer_free(&records);
    return exth;
}

int qw_mobi_write(const QwProvider *provider, const QwDocument *document,
                  const QwWriteOptions *options, QwSink *sink,
                  QwReport *report) {
    const QwFlowView *flow = qw_document_flow(document);
    const QwMetadata *metadata = qw_document_metadata(document);
    QwArena *arena;
    QwMobiWriter writer;
    QwBuffer output;
    QwBuffer exth;
    QwBuffer record0;
    size_t section_index;
    uint32_t version;
    uint32_t text_records;
    int status = QW_STATUS_OK;
    const char *name = "Quirewise";
    size_t name_length = strlen(name);

    (void)options;
    if (flow == NULL) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    version = provider != NULL && provider->id != NULL &&
                      strcmp(provider->id, "azw3") == 0
                  ? 8u
                  : 6u;
    arena = qw_arena_create(8192);
    if (arena == NULL) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    memset(&writer, 0, sizeof(writer));
    writer.arena = arena;
    writer.report = report;
    qw_buffer_init(&writer.html);
    qw_buffer_init(&writer.images);
    qw_buffer_init(&output);
    qw_buffer_init(&exth);
    qw_buffer_init(&record0);
    qw_mw_puts(&writer.html, "<html><body>\n");
    for (section_index = 0; section_index < flow->section_count;
         section_index++) {
        const QwSection *section = &flow->sections[section_index];
        size_t block_index;
        for (block_index = 0; block_index < section->block_count;
             block_index++) {
            if (qw_mw_block(&writer, &section->blocks[block_index]) !=
                QW_STATUS_OK) {
                status = QW_STATUS_ERR_OUT_OF_MEMORY;
                goto done;
            }
        }
    }
    if (writer.heading_count > 0u) {
        size_t toc_offset = writer.html.size;
        size_t entry;
        qw_mw_puts(&writer.html, "<div id=\"toc\"><h1>Contents</h1><ol>");
        for (entry = 0u; entry < writer.heading_count; entry++) {
            qw_mw_printf(&writer.html, "<li><a filepos=\"%010lu\">",
                         (unsigned long)writer.headings[entry].offset);
            qw_mw_escape(&writer.html, writer.headings[entry].text);
            qw_mw_puts(&writer.html, "</a></li>");
        }
        qw_mw_puts(&writer.html, "</ol></div>\n");
        qw_mw_printf(
            &writer.html,
            "<guide><reference type=\"toc\" title=\"Contents\" filepos=\"%010lu\"/></guide>\n",
            (unsigned long)toc_offset);
    }
    qw_mw_puts(&writer.html, "</body></html>\n");
    text_records =
        (uint32_t)((writer.html.size + 4095u) / 4096u);
    if (text_records == 0) {
        text_records = 1;
    }
    exth = qw_mw_exth(metadata, writer.image_count > 0u);
    {
        size_t header_size = 16u + 232u;
        size_t full_name_offset = header_size + exth.size;
        size_t total = full_name_offset + name_length;
        unsigned char *record;
        if (total > 0) {
            record = (unsigned char *)qw_arena_zalloc(arena, total, 4);
            if (record == NULL) {
                status = QW_STATUS_ERR_OUT_OF_MEMORY;
                goto done;
            }
            qw_mw_be16(record, 1); /* no compression */
            qw_mw_be32(record + 4, (uint32_t)writer.html.size);
            qw_mw_be16(record + 8, (uint16_t)text_records);
            qw_mw_be16(record + 10, 4096);
            qw_mw_be16(record + 12, 0);
            memcpy(record + 16, "MOBI", 4);
            qw_mw_be32(record + 20, 232);
            qw_mw_be32(record + 24, 2);
            qw_mw_be32(record + 28, 65001);
            qw_mw_be32(record + 32, 1);
            qw_mw_be32(record + 36, version);
            qw_mw_be32(record + 84, (uint32_t)full_name_offset);
            qw_mw_be32(record + 88, (uint32_t)name_length);
            qw_mw_be32(record + 128, 0x40);
            /* No NCX/index/resource records: index fields are 0xFFFFFFFF. */
            {
                static const size_t index_offsets[] = {
                    0x28, 0x2C, 0x30, 0x34, 0x38, 0x3C, 0x40, 0x44, 0x48,
                    0x4C, 0x6C, 0x70, 0x74, 0x78, 0x7C, 0xA8, 0xAC, 0xB0,
                    0xC8, 0xCC, 0xD0, 0xD4, 0xE0, 0xE4, 0xF4, 0xF8, 0xFC,
                    0x100, 0x104
                };
                size_t index;
                for (index = 0; index < sizeof(index_offsets) / sizeof(index_offsets[0]); index++) {
                    qw_mw_be32(record + index_offsets[index], 0xFFFFFFFFu);
                }
            }
            qw_mw_be32(record + 0x50, (uint32_t)(1u + text_records));
            if (writer.image_count > 0u) {
                qw_mw_be32(record + 0x6C,
                           (uint32_t)(1u + text_records));
            }
            qw_mw_be16(record + 0xC0, 1);
            qw_mw_be16(record + 0xC2, (uint16_t)text_records);
            if (exth.size > 0) {
                memcpy(record + header_size, exth.data, exth.size);
            }
            memcpy(record + full_name_offset, name, name_length);
            if (qw_buffer_append(&record0, record, total) != QW_STATUS_OK) {
                status = QW_STATUS_ERR_OUT_OF_MEMORY;
                goto done;
            }
        }
    }
    /* PalmDB container. */
    {
        size_t header_size = 78u;
        size_t image_records = writer.image_count;
        size_t table_size =
            8u * (size_t)(1u + text_records + (uint32_t)image_records);
        size_t total = header_size + table_size + record0.size +
                       (size_t)text_records * 4096u + writer.images.size;
        unsigned char *data = (unsigned char *)qw_arena_zalloc(arena, total, 8);
        unsigned char *table;
        unsigned char *cursor;
        if (data == NULL) {
            status = QW_STATUS_ERR_OUT_OF_MEMORY;
            goto done;
        }
        memcpy(data, "Quirewise MOBI", 13);
        memcpy(data + 60, "BOOK", 4);
        memcpy(data + 64, "MOBI", 4);
        qw_mw_be16(data + 76,
                   (uint16_t)(1u + text_records + (uint32_t)image_records));
        table = data + header_size;
        cursor = table + table_size;
        qw_mw_be32(table, (uint32_t)(cursor - data));
        qw_mw_be32(table + 4, 1);
        memcpy(cursor, record0.data, record0.size);
        cursor += record0.size;
        {
            uint32_t record;
            for (record = 0; record < text_records; record++) {
                size_t offset = (size_t)record * 4096u;
                size_t remaining = writer.html.size > offset
                                       ? writer.html.size - offset
                                       : 0;
                size_t length = remaining > 4096u ? 4096u : remaining;
                qw_mw_be32(table + 8u * (record + 1u),
                           (uint32_t)(cursor - data));
                qw_mw_be32(table + 8u * (record + 1u) + 4u,
                           (uint32_t)(record + 1u));
                if (length > 0) {
                    memcpy(cursor, writer.html.data + offset, length);
                }
                cursor += 4096u;
            }
        }
        {
            const unsigned char *image_cursor = writer.images.data;
            size_t image_index;
            for (image_index = 0; image_index < image_records; image_index++) {
                uint32_t payload = qw_mw_read_be32(image_cursor + 4);
                size_t record_size = 12u + (size_t)payload;
                uint32_t record_number =
                    (uint32_t)(1u + text_records + image_index);
                qw_mw_be32(table + 8u * (size_t)record_number,
                           (uint32_t)(cursor - data));
                qw_mw_be32(table + 8u * (size_t)record_number + 4u,
                           record_number);
                memcpy(cursor, image_cursor, record_size);
                cursor += record_size;
                image_cursor += record_size;
            }
        }
        if (qw_buffer_append(&output, data, total) != QW_STATUS_OK) {
            status = QW_STATUS_ERR_OUT_OF_MEMORY;
            goto done;
        }
    }
    status = qw_sink_write_all(sink, output.data, output.size);

done:
    qw_buffer_free(&writer.html);
    qw_buffer_free(&writer.images);
    qw_buffer_free(&output);
    qw_buffer_free(&exth);
    qw_buffer_free(&record0);
    qw_arena_destroy(arena);
    return status;
}
