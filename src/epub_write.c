#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "quirewise/ebook/ebook.h"
#include "quirewise/core/zip_write.h"
#include "ebook_internal.h"

/*
 * EPUB writer: projects the Flow view to a deterministic EPUB 3 package.
 *
 * Parts and their order are fixed, ZIP entries are stored with a 1980-01-01
 * timestamp, and no generator/time values are written. The single spine
 * chapter contains the whole Flow view; images are embedded when the IR carries
 * their bytes, and their package paths are emitted relative to the OPF.
 */

#define QW_EP_MAX_LIST_LEVEL 16u

typedef struct QwEpImage {
    char *name;
    const unsigned char *data;
    size_t size;
    char *media_type;
} QwEpImage;

typedef struct QwEpNavEntry {
    int level;
    char *id;
    char *text;
} QwEpNavEntry;

typedef struct QwEpubWriter {
    QwArena *arena;
    QwReport *report;
    QwBuffer body;
    QwEpImage *images;
    size_t image_count;
    QwEpNavEntry *nav;
    size_t nav_count;
    const char *cover_name;
    int list_kind[QW_EP_MAX_LIST_LEVEL];
    int list_item[QW_EP_MAX_LIST_LEVEL];
    size_t list_level;
} QwEpubWriter;

/* -------------------------------------------------------------- output --- */

static int qw_ep_puts(QwBuffer *out, const char *text) {
    return qw_buffer_append(out, text, strlen(text));
}

static int qw_ep_printf(QwBuffer *out, const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    return qw_ep_puts(out, buffer);
}

static int qw_ep_escape(QwBuffer *out, const char *text) {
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
            if (qw_ep_puts(out, replacement) != QW_STATUS_OK) {
                return QW_STATUS_ERR_OUT_OF_MEMORY;
            }
        } else if (qw_buffer_append(out, cursor, 1) != QW_STATUS_OK) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
    }
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- runs --- */

static int qw_ep_run(QwBuffer *out, const QwRun *run) {
    uint32_t flags = run->style.flags;
    int has_href = run->href != NULL && run->href[0] != '\0';
    if (has_href) {
        if (qw_ep_puts(out, "<a href=\"") != QW_STATUS_OK ||
            qw_ep_escape(out, run->href) != QW_STATUS_OK ||
            qw_ep_puts(out, "\">") != QW_STATUS_OK) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
    }
    if (flags & QW_STYLE_BOLD) {
        qw_ep_puts(out, "<strong>");
    }
    if (flags & QW_STYLE_ITALIC) {
        qw_ep_puts(out, "<em>");
    }
    if (flags & QW_STYLE_UNDERLINE) {
        qw_ep_puts(out, "<u>");
    }
    if (flags & QW_STYLE_STRIKETHROUGH) {
        qw_ep_puts(out, "<s>");
    }
    if (flags & QW_STYLE_CODE) {
        qw_ep_puts(out, "<code>");
    }
    if (flags & QW_STYLE_SUBSCRIPT) {
        qw_ep_puts(out, "<sub>");
    }
    if (flags & QW_STYLE_SUPERSCRIPT) {
        qw_ep_puts(out, "<sup>");
    }
    if (qw_ep_escape(out, run->text) != QW_STATUS_OK) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    if (flags & QW_STYLE_SUPERSCRIPT) {
        qw_ep_puts(out, "</sup>");
    }
    if (flags & QW_STYLE_SUBSCRIPT) {
        qw_ep_puts(out, "</sub>");
    }
    if (flags & QW_STYLE_CODE) {
        qw_ep_puts(out, "</code>");
    }
    if (flags & QW_STYLE_STRIKETHROUGH) {
        qw_ep_puts(out, "</s>");
    }
    if (flags & QW_STYLE_UNDERLINE) {
        qw_ep_puts(out, "</u>");
    }
    if (flags & QW_STYLE_ITALIC) {
        qw_ep_puts(out, "</em>");
    }
    if (flags & QW_STYLE_BOLD) {
        qw_ep_puts(out, "</strong>");
    }
    if (has_href) {
        qw_ep_puts(out, "</a>");
    }
    return QW_STATUS_OK;
}

static int qw_ep_runs(QwBuffer *out, const QwRun *runs, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        if (qw_ep_run(out, &runs[i]) != QW_STATUS_OK) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
    }
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- lists --- */

static int qw_ep_open_list(QwEpubWriter *writer, size_t level, QwListKind kind) {
    if (level >= QW_EP_MAX_LIST_LEVEL) {
        return QW_STATUS_OK;
    }
    qw_ep_puts(&writer->body,
               kind == QW_LIST_ORDERED ? "<ol>\n" : "<ul>\n");
    writer->list_kind[level] = kind == QW_LIST_ORDERED ? 2 : 1;
    writer->list_item[level] = 0;
    writer->list_level = level + 1u;
    return QW_STATUS_OK;
}

static int qw_ep_close_item(QwEpubWriter *writer, size_t level) {
    if (level < QW_EP_MAX_LIST_LEVEL && writer->list_item[level]) {
        qw_ep_puts(&writer->body, "</li>\n");
        writer->list_item[level] = 0;
    }
    return QW_STATUS_OK;
}

static int qw_ep_close_list(QwEpubWriter *writer, size_t level) {
    if (level >= QW_EP_MAX_LIST_LEVEL) {
        return QW_STATUS_OK;
    }
    qw_ep_close_item(writer, level);
    if (writer->list_kind[level] != 0) {
        qw_ep_puts(&writer->body,
                   writer->list_kind[level] == 2 ? "</ol>\n" : "</ul>\n");
        writer->list_kind[level] = 0;
    }
    return QW_STATUS_OK;
}

static int qw_ep_list_item(QwEpubWriter *writer, const QwBlock *block) {
    size_t level = block->list.level > 0 ? block->list.level - 1u : 0;
    QwListKind kind = block->list.kind;
    int desired = kind == QW_LIST_ORDERED ? 2 : 1;
    size_t current = writer->list_level;
    if (level >= QW_EP_MAX_LIST_LEVEL) {
        level = QW_EP_MAX_LIST_LEVEL - 1u;
    }
    while (current > level + 1u) {
        qw_ep_close_list(writer, current - 1u);
        current--;
    }
    while (current < level + 1u) {
        qw_ep_open_list(writer, current, kind);
        current++;
    }
    if (current == 0) {
        qw_ep_open_list(writer, 0, kind);
        current = 1;
    }
    if (writer->list_kind[current - 1u] != desired) {
        qw_ep_close_list(writer, current - 1u);
        qw_ep_open_list(writer, current - 1u, kind);
    }
    qw_ep_close_item(writer, current - 1u);
    qw_ep_puts(&writer->body, "<li>");
    qw_ep_runs(&writer->body, block->runs, block->run_count);
    writer->list_item[current - 1u] = 1;
    return QW_STATUS_OK;
}

static int qw_ep_close_lists(QwEpubWriter *writer) {
    while (writer->list_level > 0) {
        qw_ep_close_list(writer, writer->list_level - 1u);
        writer->list_level--;
    }
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- table --- */

static int qw_ep_table(QwBuffer *out, const QwBlock *block) {
    size_t row;
    qw_ep_puts(out, "<table>\n");
    for (row = 0; row < block->table.row_count; row++) {
        size_t cell_index;
        int header = block->table.has_header && row == 0;
        if (row == 0 && block->table.has_header) {
            qw_ep_puts(out, "<thead>\n");
        } else if (row == (block->table.has_header ? 1u : 0u) &&
                   block->table.has_header) {
            qw_ep_puts(out, "</thead>\n<tbody>\n");
        }
        qw_ep_puts(out, "<tr>");
        for (cell_index = 0; cell_index < block->table.cell_count;
             cell_index++) {
            const QwCell *cell = &block->table.cells[cell_index];
            if (cell->row != row) {
                continue;
            }
            qw_ep_puts(out, header ? "<th" : "<td");
            if (cell->column_span > 1) {
                qw_ep_printf(out, " colspan=\"%lu\"",
                             (unsigned long)cell->column_span);
            }
            if (cell->row_span > 1) {
                qw_ep_printf(out, " rowspan=\"%lu\"",
                             (unsigned long)cell->row_span);
            }
            qw_ep_puts(out, ">");
            if (cell->run_count > 0) {
                qw_ep_runs(out, cell->runs, cell->run_count);
            } else {
                qw_ep_escape(out, cell->text);
            }
            qw_ep_puts(out, header ? "</th>" : "</td>");
        }
        qw_ep_puts(out, "</tr>\n");
    }
    if (block->table.has_header) {
        qw_ep_puts(out, "</tbody>\n");
    }
    qw_ep_puts(out, "</table>\n");
    return QW_STATUS_OK;
}

/* -------------------------------------------------------------- figure --- */

static char *qw_ep_add_image(QwEpubWriter *writer, const QwImage *image) {
    QwEpImage *grown;
    const char *media_type =
        image->media_type != NULL ? image->media_type : "image/png";
    const char *ext = "png";
    char name[64];
    if (strcmp(media_type, "image/jpeg") == 0 ||
        strcmp(media_type, "image/jpg") == 0) {
        ext = "jpg";
    } else if (strcmp(media_type, "image/gif") == 0) {
        ext = "gif";
    }
    grown = (QwEpImage *)qw_arena_alloc(
        writer->arena, (writer->image_count + 1u) * sizeof(QwEpImage),
        sizeof(void *));
    if (grown == NULL) {
        return NULL;
    }
    if (writer->images != NULL && writer->image_count > 0) {
        memcpy(grown, writer->images, writer->image_count * sizeof(QwEpImage));
    }
    snprintf(name, sizeof(name), "image%lu.%s",
             (unsigned long)(writer->image_count + 1u), ext);
    grown[writer->image_count].name = qw_arena_strdup(writer->arena, name);
    grown[writer->image_count].data = image->data;
    grown[writer->image_count].size = image->size;
    grown[writer->image_count].media_type =
        qw_arena_strdup(writer->arena, media_type);
    writer->images = grown;
    writer->image_count++;
    return grown[writer->image_count - 1u].name;
}

static int qw_ep_figure(QwEpubWriter *writer, const QwBlock *block) {
    const QwImage *image = &block->figure.image;
    if (image->data != NULL && image->size > 0) {
        char *name = qw_ep_add_image(writer, image);
        if (name == NULL) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        if (writer->cover_name == NULL) {
            writer->cover_name = name;
        }
        qw_ep_puts(&writer->body, "<figure><img src=\"images/");
        qw_ep_puts(&writer->body, name);
        qw_ep_puts(&writer->body, "\" alt=\"");
        qw_ep_escape(&writer->body, image->alt);
        qw_ep_puts(&writer->body, "\"/>");
        if (block->figure.caption != NULL) {
            qw_ep_puts(&writer->body, "<figcaption>");
            qw_ep_escape(&writer->body, block->figure.caption);
            qw_ep_puts(&writer->body, "</figcaption>");
        }
        qw_ep_puts(&writer->body, "</figure>\n");
        return QW_STATUS_OK;
    }
    if (writer->report != NULL) {
        qw_report_add_warning(
            writer->report, "ebook/image_not_embedded",
            "an image without bytes was written as its description text",
            image->href);
    }
    qw_ep_puts(&writer->body, "<p>");
    qw_ep_escape(&writer->body,
                 image->alt != NULL ? image->alt : image->href);
    qw_ep_puts(&writer->body, "</p>\n");
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- blocks --- */

static const char *qw_ep_add_heading(QwEpubWriter *writer, int level,
                                     const QwBlock *block) {
    QwEpNavEntry *grown;
    QwBuffer text;
    char identifier[32];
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
        return NULL;
    }
    grown = (QwEpNavEntry *)qw_arena_alloc(
        writer->arena, (writer->nav_count + 1u) * sizeof(QwEpNavEntry),
        sizeof(void *));
    if (grown == NULL) {
        qw_buffer_free(&text);
        return NULL;
    }
    if (writer->nav != NULL && writer->nav_count > 0) {
        memcpy(grown, writer->nav, writer->nav_count * sizeof(QwEpNavEntry));
    }
    snprintf(identifier, sizeof(identifier), "sec-%lu",
             (unsigned long)(writer->nav_count + 1u));
    grown[writer->nav_count].level = level;
    grown[writer->nav_count].id =
        qw_arena_strdup(writer->arena,
            block->id && !strncmp(block->id, "epub-anchor-", 12u)
                ? block->id : identifier);
    grown[writer->nav_count].text =
        qw_arena_strdup(writer->arena, (const char *)text.data);
    writer->nav = grown;
    writer->nav_count++;
    qw_buffer_free(&text);
    return grown[writer->nav_count - 1u].id;
}

static int qw_ep_block(QwEpubWriter *writer, const QwBlock *block) {
    QwBuffer *out = &writer->body;
    switch (block->kind) {
    case QW_BLOCK_HEADING: {
        int level = block->heading_level;
        const char *anchor;
        if (level < 1) {
            level = 1;
        }
        if (level > 6) {
            level = 6;
        }
        anchor = qw_ep_add_heading(writer, level, block);
        if (anchor != NULL) {
            if (qw_ep_printf(out, "<h%d id=\"", level) != QW_STATUS_OK ||
                qw_ep_escape(out, anchor) != QW_STATUS_OK ||
                qw_ep_puts(out, "\">") != QW_STATUS_OK)
                return QW_STATUS_ERR_OUT_OF_MEMORY;
        } else {
            qw_ep_printf(out, "<h%d>", level);
        }
        qw_ep_runs(out, block->runs, block->run_count);
        qw_ep_printf(out, "</h%d>\n", level);
        break;
    }
    case QW_BLOCK_PARAGRAPH:
        if (block->id && !strncmp(block->id, "epub-anchor-", 12u)) {
            if (qw_ep_puts(out, "<p id=\"") != QW_STATUS_OK ||
                qw_ep_escape(out, block->id) != QW_STATUS_OK ||
                qw_ep_puts(out, "\">") != QW_STATUS_OK)
                return QW_STATUS_ERR_OUT_OF_MEMORY;
        } else {
            qw_ep_puts(out, "<p>");
        }
        qw_ep_runs(out, block->runs, block->run_count);
        qw_ep_puts(out, "</p>\n");
        break;
    case QW_BLOCK_LIST:
        qw_ep_list_item(writer, block);
        break;
    case QW_BLOCK_TABLE:
        qw_ep_table(out, block);
        break;
    case QW_BLOCK_CODE:
        qw_ep_puts(out, "<pre><code");
        if (block->language != NULL && block->language[0] != '\0') {
            qw_ep_puts(out, " class=\"language-");
            qw_ep_escape(out, block->language);
            qw_ep_puts(out, "\"");
        }
        qw_ep_puts(out, ">");
        qw_ep_runs(out, block->runs, block->run_count);
        qw_ep_puts(out, "</code></pre>\n");
        break;
    case QW_BLOCK_QUOTE:
        qw_ep_puts(out, "<blockquote>");
        qw_ep_runs(out, block->runs, block->run_count);
        qw_ep_puts(out, "</blockquote>\n");
        break;
    case QW_BLOCK_FIGURE:
        qw_ep_figure(writer, block);
        break;
    case QW_BLOCK_FOOTNOTE:
        if (qw_ep_puts(out, "<aside class=\"footnote\" role=\"doc-footnote\"") != QW_STATUS_OK ||
            (block->id && (qw_ep_puts(out, " id=\"") != QW_STATUS_OK ||
                           qw_ep_escape(out, block->id) != QW_STATUS_OK ||
                           qw_ep_puts(out, "\"") != QW_STATUS_OK)) ||
            qw_ep_puts(out, ">") != QW_STATUS_OK ||
            qw_ep_runs(out, block->runs, block->run_count) != QW_STATUS_OK ||
            qw_ep_puts(out, "</aside>\n") != QW_STATUS_OK)
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        break;
    case QW_BLOCK_HR:
        qw_ep_puts(out, "<hr/>\n");
        break;
    case QW_BLOCK_PAGE_BREAK:
        qw_ep_puts(out, "<div class=\"page-break\"></div>\n");
        break;
    default:
        break;
    }
    return QW_STATUS_OK;
}

/* ----------------------------------------------------------------- run --- */

int qw_epub_write(const QwProvider *provider, const QwDocument *document,
                  const QwWriteOptions *options, QwSink *sink,
                  QwReport *report) {
    const QwFlowView *flow = qw_document_flow(document);
    const QwMetadata *metadata = qw_document_metadata(document);
    QwArena *arena;
    QwEpubWriter writer;
    QwZipWriter *zip;
    QwBuffer chapter;
    QwBuffer opf;
    QwBuffer nav;
    QwBuffer cover;
    QwBuffer container;
    QwBuffer output;
    size_t section_index;
    size_t i;
    int status = QW_STATUS_OK;
    const char *language =
        metadata != NULL && metadata->language != NULL &&
                metadata->language[0] != '\0'
            ? metadata->language
            : "en";

    (void)provider;
    (void)options;
    if (flow == NULL) {
        return QW_STATUS_ERR_UNSUPPORTED;
    }
    arena = qw_arena_create(8192);
    if (arena == NULL) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    memset(&writer, 0, sizeof(writer));
    writer.arena = arena;
    writer.report = report;
    qw_buffer_init(&writer.body);
    qw_buffer_init(&chapter);
    qw_buffer_init(&opf);
    qw_buffer_init(&nav);
    qw_buffer_init(&cover);
    qw_buffer_init(&container);
    qw_buffer_init(&output);
    zip = qw_zip_writer_create(arena);
    if (zip == NULL) {
        status = QW_STATUS_ERR_OUT_OF_MEMORY;
        goto done;
    }
    for (section_index = 0; section_index < flow->section_count;
         section_index++) {
        const QwSection *section = &flow->sections[section_index];
        size_t block_index;
        for (block_index = 0; block_index < section->block_count;
             block_index++) {
            const QwBlock *block = &section->blocks[block_index];
            if (block->kind != QW_BLOCK_LIST) {
                qw_ep_close_lists(&writer);
            }
            if (qw_ep_block(&writer, block) != QW_STATUS_OK) {
                status = QW_STATUS_ERR_OUT_OF_MEMORY;
                goto done;
            }
        }
        qw_ep_close_lists(&writer);
    }

    /* Chapter XHTML. */
    qw_ep_puts(&chapter, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                         "<!DOCTYPE html>\n"
                         "<html xmlns=\"http://www.w3.org/1999/xhtml\" xml:lang=\"");
    qw_ep_escape(&chapter, language);
    qw_ep_puts(&chapter, "\" lang=\"");
    qw_ep_escape(&chapter, language);
    qw_ep_puts(&chapter, "\">\n<head><meta charset=\"utf-8\"/><title>");
    qw_ep_escape(&chapter, metadata != NULL ? metadata->title : NULL);
    qw_ep_puts(&chapter,
               "</title><link rel=\"stylesheet\" href=\"styles.css\"/></head>\n"
               "<body>\n<section>\n");
    qw_buffer_append(&chapter, writer.body.data, writer.body.size);
    qw_ep_puts(&chapter, "</section>\n</body>\n</html>\n");

    /* OPF package. */
    qw_ep_puts(&opf,
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" "
               "unique-identifier=\"pub-id\">\n<metadata "
               "xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
               "<dc:identifier id=\"pub-id\">urn:quirewise:document</dc:identifier>\n");
    if (metadata != NULL && metadata->title != NULL) {
        qw_ep_puts(&opf, "<dc:title>");
        qw_ep_escape(&opf, metadata->title);
        qw_ep_puts(&opf, "</dc:title>\n");
    }
    if (metadata != NULL && metadata->author != NULL) {
        qw_ep_puts(&opf, "<dc:creator>");
        qw_ep_escape(&opf, metadata->author);
        qw_ep_puts(&opf, "</dc:creator>\n");
    }
    qw_ep_puts(&opf, "<dc:language>");
    qw_ep_escape(&opf, language);
    qw_ep_puts(&opf, "</dc:language>\n");
    if (metadata != NULL && metadata->subject != NULL) {
        qw_ep_puts(&opf, "<dc:subject>");
        qw_ep_escape(&opf, metadata->subject);
        qw_ep_puts(&opf, "</dc:subject>\n");
    }
    qw_ep_puts(&opf,
               "<meta property=\"dcterms:modified\">1970-01-01T00:00:00Z</meta>\n");
    if (writer.cover_name != NULL) {
        qw_ep_puts(&opf, "<meta name=\"cover\" content=\"cover-image\"/>\n");
    }
    qw_ep_puts(&opf,
               "</metadata>\n<manifest>\n"
               "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" properties=\"nav\"/>\n"
               "<item id=\"ch1\" href=\"chapter1.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
               "<item id=\"css\" href=\"styles.css\" media-type=\"text/css\"/>\n");
    if (writer.cover_name != NULL) {
        qw_ep_puts(&opf,
                   "<item id=\"cover-page\" href=\"cover.xhtml\" media-type=\"application/xhtml+xml\"/>\n");
    }
    for (i = 0; i < writer.image_count; i++) {
        int is_cover =
            writer.cover_name != NULL &&
            strcmp(writer.images[i].name, writer.cover_name) == 0;
        qw_ep_printf(&opf,
                     "<item id=\"img%lu\" href=\"images/%s\" media-type=\"%s\"%s/>\n",
                     (unsigned long)(i + 1u), writer.images[i].name,
                     writer.images[i].media_type,
                     is_cover ? " properties=\"cover-image\"" : "");
    }
    qw_ep_puts(&opf, "</manifest>\n<spine>");
    if (writer.cover_name != NULL) {
        qw_ep_puts(&opf, "<itemref idref=\"cover-page\"/>");
    }
    qw_ep_puts(&opf, "<itemref idref=\"ch1\"/></spine>\n</package>\n");

    /* Navigation document, generated from the flow headings. */
    qw_ep_puts(&nav,
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<!DOCTYPE html>\n"
               "<html xmlns=\"http://www.w3.org/1999/xhtml\" "
               "xmlns:epub=\"http://www.idpf.org/2007/ops\">\n"
               "<head><title>Contents</title></head>\n<body>\n"
               "<nav epub:type=\"toc\" id=\"toc\"><h1>Contents</h1><ol>");
    if (writer.nav_count == 0u) {
        qw_ep_puts(&nav, "<li><a href=\"chapter1.xhtml\">Chapter</a></li>");
    } else {
        size_t entry;
        for (entry = 0; entry < writer.nav_count; entry++) {
            qw_ep_puts(&nav, "<li><a href=\"chapter1.xhtml#");
            qw_ep_escape(&nav, writer.nav[entry].id);
            qw_ep_puts(&nav, "\">");
            qw_ep_escape(&nav, writer.nav[entry].text);
            qw_ep_puts(&nav, "</a></li>");
        }
    }
    qw_ep_puts(&nav, "</ol></nav>\n</body>\n</html>\n");

    if (writer.cover_name != NULL) {
        qw_ep_puts(&cover,
                   "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
                   "<!DOCTYPE html>\n"
                   "<html xmlns=\"http://www.w3.org/1999/xhtml\">\n"
                   "<head><title>Cover</title><link rel=\"stylesheet\" "
                   "href=\"styles.css\"/></head>\n<body>\n"
                   "<div class=\"cover\"><img src=\"images/");
        qw_ep_escape(&cover, writer.cover_name);
        qw_ep_puts(&cover, "\" alt=\"Cover\"/></div>\n</body>\n</html>\n");
    }

    /* Container. */
    qw_ep_puts(&container,
               "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
               "<container version=\"1.0\" "
               "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">\n"
               "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
               "media-type=\"application/oebps-package+xml\"/></rootfiles>\n"
               "</container>\n");

    status = qw_zip_writer_add(zip, "mimetype", "application/epub+zip", 20);
    if (status == QW_STATUS_OK) {
        status = qw_zip_writer_add(zip, "META-INF/container.xml",
                                   container.data, container.size);
    }
    if (status == QW_STATUS_OK) {
        status = qw_zip_writer_add(zip, "OEBPS/content.opf", opf.data,
                                   opf.size);
    }
    if (status == QW_STATUS_OK) {
        status = qw_zip_writer_add(zip, "OEBPS/nav.xhtml", nav.data, nav.size);
    }
    if (status == QW_STATUS_OK && writer.cover_name != NULL) {
        status = qw_zip_writer_add(zip, "OEBPS/cover.xhtml", cover.data,
                                   cover.size);
    }
    if (status == QW_STATUS_OK) {
        status = qw_zip_writer_add(zip, "OEBPS/chapter1.xhtml", chapter.data,
                                   chapter.size);
    }
    if (status == QW_STATUS_OK) {
        static const char css[] =
            "body{font-family:serif;line-height:1.4;margin:1em}"
            "h1,h2,h3,h4,h5,h6{font-family:sans-serif}"
            "table{border-collapse:collapse}"
            "td,th{border:1px solid #999;padding:0.2em 0.4em}"
            ".cover{text-align:center;margin:0;padding:0}"
            ".cover img{max-width:100%;height:auto}";
        status = qw_zip_writer_add(zip, "OEBPS/styles.css", css,
                                   sizeof(css) - 1u);
    }
    for (i = 0; status == QW_STATUS_OK && i < writer.image_count; i++) {
        char name[96];
        snprintf(name, sizeof(name), "OEBPS/images/%s", writer.images[i].name);
        status = qw_zip_writer_add(zip, name, writer.images[i].data,
                                   writer.images[i].size);
    }
    if (status == QW_STATUS_OK) {
        status = qw_zip_writer_finish(zip, &output);
    }
    if (status == QW_STATUS_OK) {
        status = qw_sink_write_all(sink, output.data, output.size);
    }

done:
    qw_buffer_free(&output);
    qw_buffer_free(&writer.body);
    qw_buffer_free(&chapter);
    qw_buffer_free(&opf);
    qw_buffer_free(&nav);
    qw_buffer_free(&cover);
    qw_buffer_free(&container);
    qw_arena_destroy(arena);
    return status;
}
