#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quirewise/ebook/ebook.h"

/* ------------------------------------------------------------ constants -- */

static const char qw_fb2_xlink_ns[] = "http://www.w3.org/1999/xlink";

/* --------------------------------------------------------------- model --- */

typedef struct QwFb2Binary {
    char *id;
    char *media_type;
    const unsigned char *data;
    size_t size;
} QwFb2Binary;

typedef struct QwFb2 {
    QwArena *arena;
    QwDocumentBuilder *builder;
    QwReport *report;
    QwLimits limits;
    QwXmlDoc *doc;
    QwFb2Binary *binaries;
    size_t binary_count;
    size_t block_count;
    int warned_image;
} QwFb2;

/* --------------------------------------------------------------- utils --- */

static char *qw_fb2_strdup(QwFb2 *fb2, const char *text) {
    return qw_arena_strdup(fb2->arena, text);
}

static int qw_fb2_set_error(QwFb2 *fb2, QwStatus status, const char *code,
                            const char *message, const char *location) {
    QwError error;
    qw_error_set(&error, status, code, message);
    if (location != NULL) {
        qw_error_set_location(&error, location);
    }
    if (fb2->report != NULL) {
        qw_report_set_error(fb2->report, &error);
    }
    return status;
}

static void qw_fb2_warn(QwFb2 *fb2, const char *code, const char *message,
                        const char *location) {
    if (fb2->report != NULL) {
        qw_report_add_warning(fb2->report, code, message, location);
    }
}

static const char *qw_fb2_child_text(QwFb2 *fb2, const QwXmlNode *node,
                                     const char *name) {
    const QwXmlNode *child = qw_xml_child_any(node, name);
    return child != NULL ? qw_xml_text(fb2->doc, child) : NULL;
}

static void qw_fb2_append_text(QwBuffer *buffer, const char *text,
                               size_t size) {
    size_t i;
    int pending_space = 0;
    for (i = 0; i < size; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            pending_space = 1;
            continue;
        }
        if (pending_space && buffer->size > 0) {
            qw_buffer_append_byte(buffer, ' ');
        }
        pending_space = 0;
        qw_buffer_append_byte(buffer, c);
    }
}

static void qw_fb2_collect_text(QwFb2 *fb2, QwBuffer *buffer,
                                const QwXmlNode *node) {
    size_t i;
    for (i = 0; i < node->child_count; i++) {
        const QwXmlNode *child = node->children[i];
        if (child->kind == QW_XML_TEXT && child->text != NULL) {
            qw_fb2_append_text(buffer, child->text, child->text_size);
            continue;
        }
        if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "image") == 0 ||
            strcmp(child->local, "binary") == 0) {
            continue;
        }
        qw_fb2_collect_text(fb2, buffer, child);
    }
}

static const char *qw_fb2_node_text(QwFb2 *fb2, const QwXmlNode *node) {
    QwBuffer buffer;
    qw_buffer_init(&buffer);
    qw_fb2_collect_text(fb2, &buffer, node);
    if (qw_buffer_terminate(&buffer) != QW_STATUS_OK) {
        qw_buffer_free(&buffer);
        return NULL;
    }
    {
        const char *result =
            qw_arena_strdup(fb2->arena, (const char *)buffer.data);
        qw_buffer_free(&buffer);
        return result;
    }
}

static int qw_fb2_add_block(QwFb2 *fb2, QwSection *section, QwBlockKind kind,
                            QwBlock **out) {
    QwBlock *block;
    if (fb2->limits.max_blocks > 0 &&
        fb2->block_count >= fb2->limits.max_blocks) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    block = qw_flow_section_add_block(section, kind);
    if (block == NULL) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    fb2->block_count++;
    block->has_confidence = 1;
    block->confidence = 0.9;
    *out = block;
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- inline -- */

static void qw_fb2_append_run(QwFb2 *fb2, QwBlock *block, const char *text,
                              size_t size, uint32_t flags, const char *href) {
    QwRun *run;
    if (block == NULL || size == 0) {
        return;
    }
    run = qw_block_add_run(block);
    if (run == NULL) {
        return;
    }
    run->text = qw_arena_strndup(fb2->arena, text, size);
    run->style.flags = flags;
    run->href = href;
    run->has_confidence = 1;
    run->confidence = 0.9;
}

static int qw_fb2_is_block(const char *local) {
    static const char *const blocks[] = {
        "p", "section", "title", "subtitle", "epigraph", "cite", "poem",
        "stanza", "v", "table", "tr", "td", "th", "image", "empty-line",
        "annotation", "text-author", "date"};
    size_t i;
    for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
        if (strcmp(local, blocks[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static void qw_fb2_walk_inline(QwFb2 *fb2, QwBlock *block,
                               const QwXmlNode *node, uint32_t flags,
                               const char *href) {
    size_t i;
    for (i = 0; i < node->child_count; i++) {
        const QwXmlNode *child = node->children[i];
        if (child->kind == QW_XML_TEXT && child->text != NULL) {
            QwBuffer buffer;
            qw_buffer_init(&buffer);
            qw_fb2_append_text(&buffer, child->text, child->text_size);
            if (buffer.size > 0) {
                qw_fb2_append_run(fb2, block, (const char *)buffer.data,
                                  buffer.size, flags, href);
            }
            qw_buffer_free(&buffer);
            continue;
        }
        if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "emphasis") == 0) {
            qw_fb2_walk_inline(fb2, block, child, flags | QW_STYLE_ITALIC, href);
            continue;
        }
        if (strcmp(child->local, "strong") == 0) {
            qw_fb2_walk_inline(fb2, block, child, flags | QW_STYLE_BOLD, href);
            continue;
        }
        if (strcmp(child->local, "strikethrough") == 0) {
            qw_fb2_walk_inline(fb2, block, child,
                               flags | QW_STYLE_STRIKETHROUGH, href);
            continue;
        }
        if (strcmp(child->local, "sub") == 0) {
            qw_fb2_walk_inline(fb2, block, child, flags | QW_STYLE_SUBSCRIPT,
                               href);
            continue;
        }
        if (strcmp(child->local, "sup") == 0) {
            qw_fb2_walk_inline(fb2, block, child, flags | QW_STYLE_SUPERSCRIPT,
                               href);
            continue;
        }
        if (strcmp(child->local, "code") == 0) {
            qw_fb2_walk_inline(fb2, block, child, flags | QW_STYLE_CODE, href);
            continue;
        }
        if (strcmp(child->local, "a") == 0) {
            const char *target =
                qw_xml_attr_any(child, "href");
            if (target == NULL) {
                target = qw_xml_attr(child, qw_fb2_xlink_ns, "href");
            }
            qw_fb2_walk_inline(fb2, block, child, flags,
                               target != NULL ? qw_fb2_strdup(fb2, target)
                                              : href);
            continue;
        }
        if (strcmp(child->local, "image") == 0) {
            if (!fb2->warned_image) {
                fb2->warned_image = 1;
                qw_fb2_warn(fb2, "ebook/image_in_text",
                            "inline images inside text runs are dropped", NULL);
            }
            continue;
        }
        if (qw_fb2_is_block(child->local)) {
            continue;
        }
        qw_fb2_walk_inline(fb2, block, child, flags, href);
    }
}

/* --------------------------------------------------------------- blocks -- */

static int qw_fb2_emit_heading(QwFb2 *fb2, QwSection *section,
                               const QwXmlNode *title, int level) {
    QwBuffer buffer;
    QwBlock *block;
    int status;
    qw_buffer_init(&buffer);
    qw_fb2_collect_text(fb2, &buffer, title);
    if (qw_buffer_terminate(&buffer) != QW_STATUS_OK || buffer.size == 0) {
        qw_buffer_free(&buffer);
        return QW_STATUS_OK;
    }
    status = qw_fb2_add_block(fb2, section, QW_BLOCK_HEADING, &block);
    if (status != QW_STATUS_OK) {
        qw_buffer_free(&buffer);
        return status;
    }
    block->heading_level = level > 0 ? level : 1;
    qw_fb2_append_run(fb2, block, (const char *)buffer.data, buffer.size, 0,
                      NULL);
    qw_buffer_free(&buffer);
    return QW_STATUS_OK;
}

static int qw_fb2_emit_paragraph(QwFb2 *fb2, QwSection *section,
                                 const QwXmlNode *node, QwBlockKind kind) {
    QwBlock *block;
    int status;
    if (node->child_count == 0) {
        return QW_STATUS_OK;
    }
    status = qw_fb2_add_block(fb2, section, kind, &block);
    if (status != QW_STATUS_OK) {
        return status;
    }
    qw_fb2_walk_inline(fb2, block, node, 0, NULL);
    return QW_STATUS_OK;
}

static int qw_fb2_emit_table(QwFb2 *fb2, QwSection *section,
                             const QwXmlNode *table) {
    size_t rows = 0;
    size_t columns = 0;
    size_t i;
    size_t row_index = 0;
    int has_header = 0;
    QwBlock *block;
    int status;
    for (i = 0; i < table->child_count; i++) {
        const QwXmlNode *row = table->children[i];
        size_t cells = 0;
        size_t k;
        if (row->kind != QW_XML_ELEMENT || row->local == NULL ||
            strcmp(row->local, "tr") != 0) {
            continue;
        }
        rows++;
        for (k = 0; k < row->child_count; k++) {
            const QwXmlNode *cell = row->children[k];
            if (cell->kind == QW_XML_ELEMENT && cell->local != NULL &&
                (strcmp(cell->local, "td") == 0 ||
                 strcmp(cell->local, "th") == 0)) {
                cells++;
                if (rows == 1 && strcmp(cell->local, "th") == 0) {
                    has_header = 1;
                }
            }
        }
        if (cells > columns) {
            columns = cells;
        }
    }
    if (rows == 0 || columns == 0) {
        return QW_STATUS_OK;
    }
    status = qw_fb2_add_block(fb2, section, QW_BLOCK_TABLE, &block);
    if (status != QW_STATUS_OK) {
        return status;
    }
    if (qw_block_init_table(block, rows, columns, has_header) != QW_STATUS_OK) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    for (i = 0; i < table->child_count; i++) {
        const QwXmlNode *row = table->children[i];
        size_t column = 0;
        size_t k;
        if (row->kind != QW_XML_ELEMENT || row->local == NULL ||
            strcmp(row->local, "tr") != 0) {
            continue;
        }
        for (k = 0; k < row->child_count && column < columns; k++) {
            const QwXmlNode *cell = row->children[k];
            QwCell *target;
            if (cell->kind != QW_XML_ELEMENT || cell->local == NULL ||
                (strcmp(cell->local, "td") != 0 &&
                 strcmp(cell->local, "th") != 0)) {
                continue;
            }
            target = qw_table_cell(block, row_index, column);
            if (target != NULL) {
                target->text = qw_fb2_node_text(fb2, cell);
                target->is_header = row_index == 0 && has_header;
            }
            column++;
        }
        row_index++;
    }
    return QW_STATUS_OK;
}

static int qw_fb2_emit_image(QwFb2 *fb2, QwSection *section,
                             const QwXmlNode *image) {
    const char *href = qw_xml_attr_any(image, "href");
    const char *id;
    const char *media_type = NULL;
    const unsigned char *data = NULL;
    size_t data_size = 0u;
    const char *alt = qw_xml_attr_any(image, "alt");
    QwBlock *block;
    QwImage value;
    int status;
    size_t i;
    if (href == NULL) {
        return QW_STATUS_OK;
    }
    id = href[0] == '#' ? href + 1 : href;
    for (i = 0; i < fb2->binary_count; i++) {
        if (fb2->binaries[i].id != NULL &&
            strcmp(fb2->binaries[i].id, id) == 0) {
            media_type = fb2->binaries[i].media_type;
            data = fb2->binaries[i].data;
            data_size = fb2->binaries[i].size;
            break;
        }
    }
    memset(&value, 0, sizeof(value));
    value.href = qw_fb2_strdup(fb2, href);
    value.name = qw_fb2_strdup(fb2, id);
    value.media_type =
        media_type != NULL ? qw_fb2_strdup(fb2, media_type) : NULL;
    value.alt = alt != NULL && alt[0] != '\0' ? qw_fb2_strdup(fb2, alt) : NULL;
    value.data = data;
    value.size = data_size;
    status = qw_fb2_add_block(fb2, section, QW_BLOCK_FIGURE, &block);
    if (status != QW_STATUS_OK) {
        return status;
    }
    if (qw_block_set_figure(block, &value, NULL) != QW_STATUS_OK) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    if (data == NULL && !fb2->warned_image) {
        fb2->warned_image = 1;
        qw_fb2_warn(fb2, "ebook/image_not_extracted",
                    "the binary image could not be decoded from base64",
                    NULL);
    }
    return QW_STATUS_OK;
}

static int qw_fb2_read_container(QwFb2 *fb2, QwSection *section,
                                 const QwXmlNode *node, int level);

static int qw_fb2_read_child(QwFb2 *fb2, QwSection *section,
                             const QwXmlNode *child, int level) {
    if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
        return QW_STATUS_OK;
    }
    if (strcmp(child->local, "title") == 0) {
        return qw_fb2_emit_heading(fb2, section, child, level + 1);
    }
    if (strcmp(child->local, "subtitle") == 0) {
        return qw_fb2_emit_heading(fb2, section, child, level + 2);
    }
    if (strcmp(child->local, "p") == 0) {
        return qw_fb2_emit_paragraph(fb2, section, child, QW_BLOCK_PARAGRAPH);
    }
    if (strcmp(child->local, "v") == 0) {
        return qw_fb2_emit_paragraph(fb2, section, child, QW_BLOCK_PARAGRAPH);
    }
    if (strcmp(child->local, "epigraph") == 0 ||
        strcmp(child->local, "cite") == 0) {
        return qw_fb2_read_container(fb2, section, child, level);
    }
    if (strcmp(child->local, "poem") == 0 ||
        strcmp(child->local, "stanza") == 0) {
        return qw_fb2_read_container(fb2, section, child, level);
    }
    if (strcmp(child->local, "text-author") == 0 ||
        strcmp(child->local, "date") == 0) {
        return qw_fb2_emit_paragraph(fb2, section, child, QW_BLOCK_PARAGRAPH);
    }
    if (strcmp(child->local, "table") == 0) {
        return qw_fb2_emit_table(fb2, section, child);
    }
    if (strcmp(child->local, "image") == 0) {
        return qw_fb2_emit_image(fb2, section, child);
    }
    if (strcmp(child->local, "section") == 0) {
        return qw_fb2_read_container(fb2, section, child, level + 1);
    }
    if (strcmp(child->local, "empty-line") == 0) {
        return QW_STATUS_OK;
    }
    if (qw_fb2_is_block(child->local)) {
        return qw_fb2_read_container(fb2, section, child, level);
    }
    return QW_STATUS_OK;
}

static int qw_fb2_read_container(QwFb2 *fb2, QwSection *section,
                                 const QwXmlNode *node, int level) {
    size_t i;
    for (i = 0; i < node->child_count; i++) {
        int status = qw_fb2_read_child(fb2, section, node->children[i], level);
        if (status != QW_STATUS_OK) {
            return status;
        }
    }
    return QW_STATUS_OK;
}

/* FictionBook notes live in a second <body name="notes">; keep each note as a
 * footnote block so the text survives even when a writer flattens it. */
static int qw_fb2_notes_walk(QwFb2 *fb2, QwSection *section,
                             const QwXmlNode *node) {
    size_t i;
    for (i = 0; i < node->child_count; i++) {
        const QwXmlNode *child = node->children[i];
        if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "p") == 0 ||
            strcmp(child->local, "v") == 0) {
            const char *text = qw_fb2_node_text(fb2, child);
            QwBlock *block;
            if (text == NULL || text[0] == '\0') {
                continue;
            }
            if (qw_fb2_add_block(fb2, section, QW_BLOCK_FOOTNOTE, &block) ==
                QW_STATUS_OK) {
                qw_fb2_append_run(fb2, block, text, strlen(text), 0, NULL);
            }
        } else if (strcmp(child->local, "title") != 0 &&
                   strcmp(child->local, "image") != 0) {
            int status = qw_fb2_notes_walk(fb2, section, child);
            if (status != QW_STATUS_OK) {
                return status;
            }
        }
    }
    return QW_STATUS_OK;
}

/* ------------------------------------------------------------- metadata -- */

static void qw_fb2_metadata(QwFb2 *fb2, const QwXmlNode *root) {
    const QwXmlNode *description = qw_xml_child_any(root, "description");
    const QwXmlNode *title_info;
    const QwXmlNode *document_info;
    QwMetadata *metadata = qw_document_builder_metadata(fb2->builder);
    if (description == NULL || metadata == NULL) {
        return;
    }
    title_info = qw_xml_child_any(description, "title-info");
    document_info = qw_xml_child_any(description, "document-info");
    if (title_info != NULL) {
        const QwXmlNode *author = qw_xml_child_any(title_info, "author");
        const char *value;
        value = qw_fb2_child_text(fb2, title_info, "book-title");
        if (value != NULL) {
            metadata->title = qw_fb2_strdup(fb2, value);
        }
        value = qw_fb2_child_text(fb2, title_info, "lang");
        if (value != NULL) {
            metadata->language = qw_fb2_strdup(fb2, value);
        }
        if (author != NULL) {
            QwBuffer buffer;
            const char *first = qw_fb2_child_text(fb2, author, "first-name");
            const char *middle = qw_fb2_child_text(fb2, author, "middle-name");
            const char *last = qw_fb2_child_text(fb2, author, "last-name");
            qw_buffer_init(&buffer);
            if (first != NULL) {
                qw_buffer_append(&buffer, first, strlen(first));
            }
            if (middle != NULL) {
                if (buffer.size > 0) {
                    qw_buffer_append_byte(&buffer, ' ');
                }
                qw_buffer_append(&buffer, middle, strlen(middle));
            }
            if (last != NULL) {
                if (buffer.size > 0) {
                    qw_buffer_append_byte(&buffer, ' ');
                }
                qw_buffer_append(&buffer, last, strlen(last));
            }
            if (buffer.size > 0 &&
                qw_buffer_terminate(&buffer) == QW_STATUS_OK) {
                metadata->author =
                    qw_arena_strdup(fb2->arena, (const char *)buffer.data);
            }
            qw_buffer_free(&buffer);
        }
        {
            const QwXmlNode *annotation =
                qw_xml_child_any(title_info, "annotation");
            if (annotation != NULL) {
                metadata->subject = qw_fb2_node_text(fb2, annotation);
            }
        }
    }
    if (document_info != NULL) {
        const char *value = qw_fb2_child_text(fb2, document_info, "date");
        if (value != NULL) {
            metadata->created = qw_fb2_strdup(fb2, value);
        }
    }
}

/* ---------------------------------------------------------------- repair --- */

static QwXmlDoc *qw_fb2_repair_structure(QwFb2 *fb2, const unsigned char *data,
                                        size_t size) {
    const char *text = (const char *)data;
    const char *body = strstr(text, "<body");
    const char *body_end;
    QwBuffer rebuilt;
    QwXmlDoc *doc;
    if (body == NULL) {
        return NULL;
    }
    body_end = strstr(body, "</body>");
    qw_buffer_init(&rebuilt);
    qw_buffer_append(&rebuilt,
                     "<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\">",
                     strlen("<FictionBook xmlns=\"http://www.gribuser.ru/xml/fictionbook/2.0\">"));
    if (body_end != NULL) {
        qw_buffer_append(&rebuilt, body, (size_t)(body_end - body) + 7u);
    } else {
        qw_buffer_append(&rebuilt, body, size - (size_t)(body - text));
        qw_buffer_append(&rebuilt, "</body>", 7);
    }
    qw_buffer_append(&rebuilt, "</FictionBook>",
                     strlen("</FictionBook>"));
    doc = qw_xml_parse(fb2->arena, rebuilt.data, rebuilt.size, &fb2->limits,
                       NULL);
    qw_buffer_free(&rebuilt);
    return doc;
}

static void qw_fb2_strip_tags(QwBuffer *out, const char *start, size_t size) {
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

static void qw_fb2_add_repair(QwReport *report, QwRepairLevel level,
                              const char *code, const char *detail,
                              double confidence) {
    if (report == NULL) {
        return;
    }
    qw_report_add_warning(report, code, detail, NULL);
    qw_report_add_repair_action(report, level, QW_DAMAGE_STRUCTURE, code,
                                detail, confidence, 1);
}

static int qw_fb2_salvage(QwFb2 *fb2, QwSection *section,
                          const unsigned char *data, size_t size) {
    const char *text = (const char *)data;
    size_t cursor = 0;
    int blocks = 0;
    while (cursor + 2u < size) {
        const char *open;
        const char *close;
        int heading = 0;
        size_t tag_length;
        if ((open = strstr(text + cursor, "<title")) != NULL) {
            heading = 1;
        } else {
            open = strstr(text + cursor, "<p");
        }
        if (open == NULL) {
            break;
        }
        if (!heading && open[2] != '>' && open[2] != ' ' && open[2] != '\t' &&
            open[2] != '\n') {
            cursor = (size_t)(open - text) + 2u;
            continue;
        }
        tag_length = (size_t)(strchr(open, '>') - open) + 1u;
        close = strstr(open + tag_length, heading ? "</title>" : "</p>");
        if (close == NULL) {
            break;
        }
        if (heading) {
            QwBuffer buffer;
            QwBlock *block;
            qw_buffer_init(&buffer);
            qw_fb2_strip_tags(&buffer, open + tag_length,
                              (size_t)(close - (open + tag_length)));
            if (qw_buffer_terminate(&buffer) == QW_STATUS_OK &&
                buffer.size > 0 &&
                qw_fb2_add_block(fb2, section, QW_BLOCK_HEADING, &block) ==
                    QW_STATUS_OK) {
                block->heading_level = 2;
                qw_fb2_append_run(fb2, block, (const char *)buffer.data,
                                  buffer.size, 0, NULL);
                blocks++;
            }
            qw_buffer_free(&buffer);
        } else {
            QwBuffer buffer;
            QwBlock *block;
            qw_buffer_init(&buffer);
            qw_fb2_strip_tags(&buffer, open + tag_length,
                              (size_t)(close - (open + tag_length)));
            if (qw_buffer_terminate(&buffer) == QW_STATUS_OK &&
                buffer.size > 0 &&
                qw_fb2_add_block(fb2, section, QW_BLOCK_PARAGRAPH, &block) ==
                    QW_STATUS_OK) {
                qw_fb2_append_run(fb2, block, (const char *)buffer.data,
                                  buffer.size, 0, NULL);
                blocks++;
            }
            qw_buffer_free(&buffer);
        }
        cursor = (size_t)(close - text) + (heading ? 8u : 4u);
    }
    return blocks;
}

/* ------------------------------------------------------------ encoding --- */

/* Windows-1251 upper half (0x80..0xFF). */
static const uint16_t qw_fb2_cp1251[128] = {
    0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021,
    0x20AC, 0x2030, 0x0409, 0x2039, 0x040A, 0x040C, 0x040B, 0x040F,
    0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x0098, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F,
    0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490, 0x00A6, 0x00A7,
    0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407,
    0x00B0, 0x00B1, 0x0406, 0x0456, 0x0491, 0x00B5, 0x00B6, 0x00B7,
    0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457,
    0x0410, 0x0411, 0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417,
    0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
    0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427,
    0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D, 0x042E, 0x042F,
    0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437,
    0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
    0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447,
    0x0448, 0x0449, 0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F};

static void qw_fb2_append_cp(QwBuffer *out, uint32_t cp) {
    unsigned char bytes[4];
    size_t length;
    if (cp < 0x80u) {
        bytes[0] = (unsigned char)cp;
        length = 1u;
    } else if (cp < 0x800u) {
        bytes[0] = (unsigned char)(0xC0u | (cp >> 6));
        bytes[1] = (unsigned char)(0x80u | (cp & 0x3Fu));
        length = 2u;
    } else if (cp < 0x10000u) {
        bytes[0] = (unsigned char)(0xE0u | (cp >> 12));
        bytes[1] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
        bytes[2] = (unsigned char)(0x80u | (cp & 0x3Fu));
        length = 3u;
    } else {
        bytes[0] = (unsigned char)(0xF0u | (cp >> 18));
        bytes[1] = (unsigned char)(0x80u | ((cp >> 12) & 0x3Fu));
        bytes[2] = (unsigned char)(0x80u | ((cp >> 6) & 0x3Fu));
        bytes[3] = (unsigned char)(0x80u | (cp & 0x3Fu));
        length = 4u;
    }
    qw_buffer_append(out, bytes, length);
}

static void qw_fb2_detect_encoding(const unsigned char *data, size_t size,
                                   char *out, size_t capacity) {
    size_t limit;
    size_t i;
    if (capacity == 0u) {
        return;
    }
    out[0] = '\0';
    if (size >= 2u && data[0] == 0xFFu && data[1] == 0xFEu) {
        snprintf(out, capacity, "utf-16le");
        return;
    }
    if (size >= 2u && data[0] == 0xFEu && data[1] == 0xFFu) {
        snprintf(out, capacity, "utf-16be");
        return;
    }
    if (size >= 3u && data[0] == 0xEFu && data[1] == 0xBBu &&
        data[2] == 0xBFu) {
        snprintf(out, capacity, "utf-8");
        return;
    }
    limit = size < 256u ? size : 256u;
    for (i = 0u; i + 8u <= limit; i++) {
        size_t j;
        if (tolower((unsigned char)data[i]) != 'e') {
            continue;
        }
        if (memcmp(data + i, "encoding", 8) != 0 &&
            !(tolower((unsigned char)data[i + 1]) == 'n' &&
              tolower((unsigned char)data[i + 2]) == 'c' &&
              tolower((unsigned char)data[i + 3]) == 'o' &&
              tolower((unsigned char)data[i + 4]) == 'd' &&
              tolower((unsigned char)data[i + 5]) == 'i' &&
              tolower((unsigned char)data[i + 6]) == 'n' &&
              tolower((unsigned char)data[i + 7]) == 'g')) {
            continue;
        }
        j = i + 8u;
        while (j < limit && (data[j] == ' ' || data[j] == '\t' ||
                             data[j] == '=')) {
            j++;
        }
        if (j >= limit || (data[j] != '"' && data[j] != '\'')) {
            continue;
        }
        {
            char quote = (char)data[j++];
            size_t length = 0u;
            while (j < limit && (char)data[j] != quote && length + 1u < capacity) {
                out[length++] = (char)tolower((unsigned char)data[j++]);
            }
            out[length] = '\0';
        }
        return;
    }
}

/* Returns 1 when a conversion happened, 0 for a no-op, -1 for unsupported. */
static int qw_fb2_transcode(QwArena *arena, const unsigned char *data,
                            size_t size, const char *encoding,
                            QwBuffer *out) {
    size_t i;
    if (encoding == NULL || encoding[0] == '\0' ||
        strcmp(encoding, "utf-8") == 0 || strcmp(encoding, "utf8") == 0) {
        if (size >= 3u && data[0] == 0xEFu && data[1] == 0xBBu &&
            data[2] == 0xBFu) {
            qw_buffer_append(out, data + 3u, size - 3u);
            return 1;
        }
        return 0;
    }
    if (strcmp(encoding, "windows-1251") == 0 ||
        strcmp(encoding, "cp1251") == 0) {
        for (i = 0u; i < size; i++) {
            unsigned char byte = data[i];
            if (byte < 0x80u) {
                qw_buffer_append_byte(out, byte);
            } else {
                qw_fb2_append_cp(out, qw_fb2_cp1251[byte - 0x80u]);
            }
        }
        return 1;
    }
    if (strcmp(encoding, "utf-16le") == 0 || strcmp(encoding, "utf-16") == 0 ||
        strcmp(encoding, "utf-16be") == 0) {
        int big_endian = strcmp(encoding, "utf-16be") == 0;
        i = 0u;
        if (size >= 2u && data[0] == 0xFFu && data[1] == 0xFEu) {
            big_endian = 0;
            i = 2u;
        } else if (size >= 2u && data[0] == 0xFEu && data[1] == 0xFFu) {
            big_endian = 1;
            i = 2u;
        }
        while (i + 1u < size) {
            uint32_t unit = big_endian
                                ? ((uint32_t)data[i] << 8) | data[i + 1u]
                                : ((uint32_t)data[i + 1u] << 8) | data[i];
            i += 2u;
            if (unit >= 0xD800u && unit <= 0xDBFFu && i + 1u < size) {
                uint32_t low = big_endian
                                   ? ((uint32_t)data[i] << 8) | data[i + 1u]
                                   : ((uint32_t)data[i + 1u] << 8) | data[i];
                if (low >= 0xDC00u && low <= 0xDFFFu) {
                    unit = 0x10000u + ((unit - 0xD800u) << 10) +
                           (low - 0xDC00u);
                    i += 2u;
                }
            }
            qw_fb2_append_cp(out, unit);
        }
        return 1;
    }
    (void)arena;
    return -1;
}

/* The XML layer accepts UTF-8 input but validates the declaration; after
 * transcoding, rewrite the encoding attribute to utf-8. */
static QwStatus qw_fb2_rewrite_declaration(const unsigned char *data,
                                           size_t size, QwBuffer *out) {
    size_t limit = size < 256u ? size : 256u;
    size_t start = SIZE_MAX;
    size_t end = SIZE_MAX;
    size_t i;
    for (i = 0u; i + 5u <= limit; i++) {
        if (memcmp(data + i, "<?xml", 5) == 0) {
            start = i;
            break;
        }
    }
    if (start != SIZE_MAX) {
        for (i = start; i + 1u < limit; i++) {
            if (data[i] == '?' && data[i + 1u] == '>') {
                end = i;
                break;
            }
        }
    }
    if (start == SIZE_MAX || end == SIZE_MAX) {
        return qw_buffer_append(out, data, size);
    }
    for (i = start; i + 8u <= end; i++) {
        size_t j;
        if (tolower((unsigned char)data[i]) != 'e' ||
            tolower((unsigned char)data[i + 1u]) != 'n' ||
            tolower((unsigned char)data[i + 2u]) != 'c' ||
            tolower((unsigned char)data[i + 3u]) != 'o' ||
            tolower((unsigned char)data[i + 4u]) != 'd' ||
            tolower((unsigned char)data[i + 5u]) != 'i' ||
            tolower((unsigned char)data[i + 6u]) != 'n' ||
            tolower((unsigned char)data[i + 7u]) != 'g') {
            continue;
        }
        j = i + 8u;
        while (j < end && (data[j] == ' ' || data[j] == '\t' ||
                           data[j] == '=')) {
            j++;
        }
        if (j >= end || (data[j] != '"' && data[j] != '\'')) {
            continue;
        }
        {
            char quote = (char)data[j++];
            while (j < end && (char)data[j] != quote) {
                j++;
            }
            if (j >= end) {
                continue;
            }
            if (qw_buffer_append(out, data, i) != QW_STATUS_OK ||
                qw_buffer_append(out, "encoding=\"utf-8\"", 16) !=
                    QW_STATUS_OK ||
                qw_buffer_append(out, data + j + 1u, size - (j + 1u)) !=
                    QW_STATUS_OK) {
                return QW_STATUS_ERR_OUT_OF_MEMORY;
            }
            return QW_STATUS_OK;
        }
    }
    return qw_buffer_append(out, data, size);
}

static int qw_fb2_base64_value(unsigned char c) {    if (c >= 'A' && c <= 'Z') {
        return (int)(c - 'A');
    }
    if (c >= 'a' && c <= 'z') {
        return (int)(c - 'a') + 26;
    }
    if (c >= '0' && c <= '9') {
        return (int)(c - '0') + 52;
    }
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

static void qw_fb2_decode_base64(QwFb2 *fb2, const char *text,
                                 const unsigned char **out, size_t *out_size) {
    size_t length = strlen(text);
    unsigned char *data =
        (unsigned char *)qw_arena_alloc(fb2->arena, length / 4u * 3u + 3u, 1);
    uint32_t accumulator = 0u;
    int bits = 0;
    size_t count = 0u;
    size_t i;
    if (data == NULL) {
        *out = NULL;
        *out_size = 0u;
        return;
    }
    for (i = 0u; i < length; i++) {
        int value;
        unsigned char c = (unsigned char)text[i];
        if (c == '=') {
            break;
        }
        value = qw_fb2_base64_value(c);
        if (value < 0) {
            continue;
        }
        accumulator = (accumulator << 6) | (uint32_t)value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            data[count++] = (unsigned char)((accumulator >> bits) & 0xFFu);
        }
    }
    *out = data;
    *out_size = count;
}

/* ---------------------------------------------------------------- read --- */

static int qw_fb2_read(const QwProvider *provider, QwSource *source,
                       const QwReadOptions *options,
                       QwDocumentBuilder *builder, QwReport *report) {
    QwFb2 fb2;
    QwLimits limits;
    QwBuffer buffer;
    QwError error;
    const QwXmlNode *root;
    const QwXmlNode *body;
    QwSection *section;
    int repair_level = QW_REPAIR_NONE;
    int status;
    size_t i;

    (void)provider;
    memset(&fb2, 0, sizeof(fb2));
    fb2.arena = qw_document_builder_arena(builder);
    fb2.builder = builder;
    fb2.report = report;
    qw_limits_init(&limits);
    if (options != NULL) {
        limits = options->limits;
        repair_level = options->repair_level;
    }
    qw_limits_apply_defaults(&limits);
    fb2.limits = limits;
    qw_error_clear(&error);
    qw_buffer_init(&buffer);
    status = qw_source_read_all(source, &buffer, &limits, &error);
    if (status != QW_STATUS_OK) {
        qw_buffer_free(&buffer);
        if (report != NULL) {
            qw_report_set_error(report, &error);
        }
        return status;
    }
    {
        char encoding[32];
        QwBuffer converted;
        int result;
        qw_fb2_detect_encoding(buffer.data, buffer.size, encoding,
                               sizeof(encoding));
        qw_buffer_init(&converted);
        result = qw_fb2_transcode(fb2.arena, buffer.data, buffer.size, encoding,
                                  &converted);
        if (result < 0) {
            qw_buffer_free(&converted);
            qw_buffer_free(&buffer);
            return qw_fb2_set_error(
                &fb2, QW_STATUS_ERR_UNSUPPORTED, "ebook/fb2_encoding",
                "the FictionBook encoding is not supported (UTF-8, "
                "Windows-1251 and UTF-16 are accepted)",
                NULL);
        }
        if (result > 0) {
            QwBuffer rewritten;
            QwStatus rewrite_status;
            qw_buffer_init(&rewritten);
            rewrite_status = qw_fb2_rewrite_declaration(
                converted.data, converted.size, &rewritten);
            qw_buffer_free(&converted);
            qw_buffer_free(&buffer);
            if (rewrite_status != QW_STATUS_OK) {
                qw_buffer_free(&rewritten);
                return QW_STATUS_ERR_OUT_OF_MEMORY;
            }
            buffer = rewritten;
        } else {
            qw_buffer_free(&converted);
        }
    }
    fb2.doc = qw_xml_parse(fb2.arena, buffer.data, buffer.size, &limits, &error);
    if (fb2.doc == NULL && repair_level >= QW_REPAIR_R1) {
        QwXmlDoc *repaired =
            qw_fb2_repair_structure(&fb2, buffer.data, buffer.size);
        if (repaired != NULL) {
            fb2.doc = repaired;
            qw_fb2_add_repair(report, QW_REPAIR_R1, "ebook/rebuild_document",
                              "rebuilt the FictionBook root around the body",
                              0.8);
        }
    }
    if (fb2.doc == NULL) {
        if (repair_level >= QW_REPAIR_R2) {
            section = qw_builder_add_flow_section(builder);
            if (section != NULL &&
                qw_fb2_salvage(&fb2, section, buffer.data, buffer.size) > 0) {
                qw_document_builder_set_provenance_confidence(builder, 0.6, 1);
                qw_fb2_add_repair(report, QW_REPAIR_R2, "ebook/salvage_text",
                                  "salvaged text from the raw FictionBook bytes",
                                  0.6);
                qw_buffer_free(&buffer);
                return QW_STATUS_OK;
            }
        }
        qw_buffer_free(&buffer);
        if (report != NULL) {
            qw_report_set_error(report, &error);
        }
        return qw_error_is_set(&error) ? (QwStatus)error.status
                                       : QW_STATUS_ERR_FORMAT;
    }
    root = qw_xml_root(fb2.doc);
    if (root == NULL || root->local == NULL ||
        strcmp(root->local, "FictionBook") != 0) {
        if (repair_level >= QW_REPAIR_R1) {
            QwXmlDoc *repaired =
                qw_fb2_repair_structure(&fb2, buffer.data, buffer.size);
            if (repaired != NULL) {
                fb2.doc = repaired;
                root = qw_xml_root(fb2.doc);
                if (root != NULL && root->local != NULL &&
                    strcmp(root->local, "FictionBook") == 0) {
                    qw_fb2_add_repair(
                        report, QW_REPAIR_R1, "ebook/rebuild_document",
                        "rebuilt the FictionBook root around the body", 0.8);
                }
            }
        }
        if (root == NULL || root->local == NULL ||
            strcmp(root->local, "FictionBook") != 0) {
            if (repair_level >= QW_REPAIR_R2) {
                QwSection *salvaged = qw_builder_add_flow_section(builder);
                if (salvaged != NULL &&
                    qw_fb2_salvage(&fb2, salvaged, buffer.data,
                                   buffer.size) > 0) {
                    qw_document_builder_set_provenance_confidence(builder, 0.6,
                                                                  1);
                    qw_fb2_add_repair(
                        report, QW_REPAIR_R2, "ebook/salvage_text",
                        "salvaged text from the raw FictionBook bytes", 0.6);
                    qw_buffer_free(&buffer);
                    return QW_STATUS_OK;
                }
            }
            qw_buffer_free(&buffer);
            return qw_fb2_set_error(&fb2, QW_STATUS_ERR_FORMAT, "ebook/not_fb2",
                                    "the document root is not a FictionBook body",
                                    NULL);
        }
    }
    for (i = 0; i < root->child_count; i++) {
        const QwXmlNode *node = root->children[i];
        if (node->kind == QW_XML_ELEMENT && node->local != NULL &&
            strcmp(node->local, "binary") == 0) {
            QwFb2Binary *grown = (QwFb2Binary *)qw_arena_alloc(
                fb2.arena, (fb2.binary_count + 1u) * sizeof(QwFb2Binary),
                sizeof(void *));
            if (grown == NULL) {
                qw_buffer_free(&buffer);
                return QW_STATUS_ERR_OUT_OF_MEMORY;
            }
            if (fb2.binaries != NULL && fb2.binary_count > 0) {
                memcpy(grown, fb2.binaries,
                       fb2.binary_count * sizeof(QwFb2Binary));
            }
            grown[fb2.binary_count].id =
                qw_fb2_strdup(&fb2, qw_xml_attr_any(node, "id"));
            grown[fb2.binary_count].media_type = qw_fb2_strdup(
                &fb2, qw_xml_attr_any(node, "content-type"));
            {
                const char *base64 = qw_xml_text(fb2.doc, node);
                if (base64 != NULL) {
                    qw_fb2_decode_base64(&fb2, base64,
                                         &grown[fb2.binary_count].data,
                                         &grown[fb2.binary_count].size);
                }
            }
            fb2.binaries = grown;
            fb2.binary_count++;
        }
    }
    qw_fb2_metadata(&fb2, root);
    qw_document_builder_set_provenance_confidence(builder, 0.9, 1);
    body = qw_xml_child_any(root, "body");
    if (body == NULL) {
        qw_buffer_free(&buffer);
        return qw_fb2_set_error(&fb2, QW_STATUS_ERR_FORMAT,
                                "ebook/fb2_malformed",
                                "the FictionBook has no body", NULL);
    }
    section = qw_builder_add_flow_section(builder);
    if (section == NULL) {
        qw_buffer_free(&buffer);
        return QW_STATUS_ERR_INTERNAL;
    }
    status = qw_fb2_read_container(&fb2, section, body, 0);
    if (status == QW_STATUS_OK) {
        for (i = 0; i < root->child_count; i++) {
            const QwXmlNode *candidate = root->children[i];
            const char *name;
            if (candidate->kind != QW_XML_ELEMENT ||
                candidate->local == NULL || candidate == body ||
                strcmp(candidate->local, "body") != 0) {
                continue;
            }
            name = qw_xml_attr_any(candidate, "name");
            if (name != NULL && strcmp(name, "notes") == 0) {
                status = qw_fb2_notes_walk(&fb2, section, candidate);
                if (status != QW_STATUS_OK) {
                    break;
                }
            }
        }
    }
    qw_buffer_free(&buffer);
    if (status != QW_STATUS_OK) {
        return status;
    }
    if (fb2.block_count == 0) {
        return qw_fb2_set_error(&fb2, QW_STATUS_ERR_FORMAT,
                                "ebook/fb2_no_content",
                                "the FictionBook body has no readable content",
                                NULL);
    }
    return QW_STATUS_OK;
}

/* ------------------------------------------------------------ provider --- */

static const char *const qw_fb2_formats[] = {"fb2"};
static const QwExtension qw_fb2_extensions[] = {{".fb2", "fb2"}};
static const char *const qw_fb2_oracles[] = {"fb2c", "pandoc"};

static const QwProvider qw_fb2_provider_descriptor = {
    "fb2",
    "1",
    qw_fb2_formats,
    1,
    qw_fb2_extensions,
    1,
    {QW_VIEW_MASK(QW_VIEW_FLOW), QW_TIER_T1, QW_QUALITY_A,
     QW_REPAIR_MASK_R1 | QW_REPAIR_MASK_R2, qw_fb2_read},
    {NULL, 0, 0, 0, 0, QW_TIER_T3, QW_QUALITY_C, NULL},
    {0, 0, 0, 0, 0, 0, 0},
    {"corpus/quirewise-ebook/fb2@1.0", qw_fb2_oracles, 2, "reports/quirewise-ebook/fb2.json"},
    NULL,
    0};

const QwProvider *quirewise_fb2_provider(void) {
    return &qw_fb2_provider_descriptor;
}
