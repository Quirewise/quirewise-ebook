#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quirewise/ebook/ebook.h"
#include "ebook_internal.h"

/* ------------------------------------------------------------ constants -- */

/* --------------------------------------------------------------- model --- */

typedef struct QwEpubItem {
    char *id;
    char *href;
    char *media_type;
    char *properties;
} QwEpubItem;

typedef struct QwEpubItemRef {
    char *idref;
    int linear;
} QwEpubItemRef;

/* Resolve chapter-scoped fragments after reading the entire spine. */
typedef struct QwEpubFragment {
    const char *key;
    const char *destination;
    QwRun *reference;
} QwEpubFragment;

typedef struct QwEpub {
    QwArena *arena;
    QwDocumentBuilder *builder;
    QwReport *report;
    QwZip *zip;
    QwLimits limits;
    QwXmlDoc *opf_doc;
    char *opf_dir;
    char *chapter_dir;
    const char *chapter_path;
    QwEpubFragment *fragments;
    size_t fragment_count;
    size_t fragment_capacity;
    int fragment_error;
    size_t block_count;
    int warned_image;
    int warned_media;
    int zip_error_status;
} QwEpub;

/* --------------------------------------------------------------- utils --- */

static int qw_epub_token(const char *list, const char *wanted) {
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

/* A marker with neither pointer records an explicit noteref. Ordinary links
 * can point to non-note fragments and do not require a footnote target. */
static int qw_epub_fragment(QwEpub *epub, const char *key, const char *destination,
                            QwRun *reference) {
    QwEpubFragment *entry;
    if (!key) return QW_STATUS_ERR_OUT_OF_MEMORY;
    if (*key == '#') {
        key = qw_arena_printf(epub->arena, "%s%s", epub->chapter_path, key);
        if (!key) return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    if (epub->fragment_count == epub->fragment_capacity) {
        size_t capacity = epub->fragment_capacity ? epub->fragment_capacity * 2u : 16u;
        if (capacity <= epub->fragment_capacity || capacity > SIZE_MAX / sizeof(*entry))
            return QW_STATUS_ERR_RESOURCE_LIMIT;
        entry = qw_arena_alloc(epub->arena, capacity * sizeof(*entry), sizeof(void *));
        if (!entry) return QW_STATUS_ERR_OUT_OF_MEMORY;
        if (epub->fragment_count)
            memcpy(entry, epub->fragments, epub->fragment_count * sizeof(*entry));
        epub->fragments = entry;
        epub->fragment_capacity = capacity;
    }
    entry = &epub->fragments[epub->fragment_count++];
    entry->key = key;
    entry->destination = destination;
    entry->reference = reference;
    return QW_STATUS_OK;
}

static int qw_epub_compare_fragments(const void *a, const void *b) {
    return strcmp(((const QwEpubFragment *)a)->key, ((const QwEpubFragment *)b)->key);
}

static void qw_epub_bind_notes(QwEpub *epub) {
    QwEpubFragment *items = epub->fragments;
    size_t i = 0;
    if (!epub->fragment_count) return;
    qsort(items, epub->fragment_count, sizeof(*items), qw_epub_compare_fragments);
    while (i < epub->fragment_count) {
        size_t j = i, destinations = 0;
        int required = 0;
        const char *destination = NULL;
        while (j < epub->fragment_count && !strcmp(items[i].key, items[j].key)) {
            if (items[j].destination) {
                destination = items[j].destination;
                ++destinations;
            } else if (!items[j].reference) {
                required = 1;
            }
            ++j;
        }
        if (destinations > 1 && epub->report)
            qw_report_add_warning(epub->report, "ebook/ambiguous_footnote",
                                  "multiple notes share an anchor", items[i].key);
        if (!destinations && required && epub->report)
            qw_report_add_warning(epub->report, "ebook/missing_footnote",
                                  "the referenced note was not found", items[i].key);
        for (; i < j; ++i) {
            if (destinations == 1 && items[i].reference)
                items[i].reference->href = destination;
        }
    }
}

static char *qw_epub_strdup(QwEpub *epub, const char *text) {
    return qw_arena_strdup(epub->arena, text);
}

static int qw_epub_set_error(QwEpub *epub, QwStatus status, const char *code,
                             const char *message, const char *location) {
    QwError error;
    qw_error_set(&error, status, code, message);
    if (location != NULL) {
        qw_error_set_location(&error, location);
    }
    if (epub->report != NULL) {
        qw_report_set_error(epub->report, &error);
    }
    return status;
}

static void qw_epub_warn(QwEpub *epub, const char *code, const char *message,
                         const char *location) {
    if (epub->report != NULL) {
        qw_report_add_warning(epub->report, code, message, location);
    }
}

/* Resolves `target` relative to `base`, normalising .. segments. */
static char *qw_epub_resolve(QwEpub *epub, const char *base,
                             const char *target) {
    char buffer[1024];
    size_t used = 0;
    const char *cursor;
    if (target == NULL) {
        return NULL;
    }
    if (target[0] == '/') {
        target++;
    } else if (base != NULL && base[0] != '\0') {
        size_t length = strlen(base);
        if (length >= sizeof(buffer)) {
            return NULL;
        }
        memcpy(buffer, base, length);
        used = length;
    }
    cursor = target;
    while (*cursor != '\0') {
        const char *slash = strchr(cursor, '/');
        size_t length = slash != NULL ? (size_t)(slash - cursor) : strlen(cursor);
        if (length == 2 && cursor[0] == '.' && cursor[1] == '.') {
            while (used > 0 && buffer[used - 1u] != '/') {
                used--;
            }
            if (used > 0) {
                used--;
            }
        } else if (length > 0 && !(length == 1 && cursor[0] == '.')) {
            if (used > 0 && buffer[used - 1u] != '/') {
                if (used + 1u >= sizeof(buffer)) {
                    return NULL;
                }
                buffer[used++] = '/';
            }
            if (used + length >= sizeof(buffer)) {
                return NULL;
            }
            memcpy(buffer + used, cursor, length);
            used += length;
        }
        if (slash == NULL) {
            break;
        }
        cursor = slash + 1;
    }
    buffer[used] = '\0';
    return qw_epub_strdup(epub, buffer);
}

static char *qw_epub_dirname(QwEpub *epub, const char *path) {
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        return qw_epub_strdup(epub, "");
    }
    return qw_arena_strndup(epub->arena, path, (size_t)(slash - path));
}

static QwXmlDoc *qw_epub_load_xml(QwEpub *epub, const char *path) {
    const QwZipEntry *entry = qw_zip_find(epub->zip, path);
    QwBuffer buffer;
    QwXmlDoc *doc;
    if (entry == NULL) {
        return NULL;
    }
    qw_buffer_init(&buffer);
    {
        int zip_status = qw_zip_read(epub->zip, entry, &buffer, NULL);
        if (zip_status != QW_STATUS_OK) {
            if (zip_status == QW_STATUS_ERR_RESOURCE_LIMIT) {
                epub->zip_error_status = zip_status;
            }
            qw_buffer_free(&buffer);
            return NULL;
        }
    }
    doc = qw_xml_parse(epub->arena, buffer.data, buffer.size, &epub->limits,
                       NULL);
    qw_buffer_free(&buffer);
    return doc;
}

/* Appends text with whitespace runs collapsed to one space, keeping a single
 * leading/trailing space so inline elements stay separated. */
static void qw_epub_append_space(QwBuffer *buffer) {
    if (buffer->size > 0 && buffer->data[buffer->size - 1u] == ' ') {
        return;
    }
    qw_buffer_append_byte(buffer, ' ');
}

static void qw_epub_append_text(QwBuffer *buffer, const char *text,
                                size_t size) {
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

static int qw_epub_is_block(const char *local) {
    static const char *const blocks[] = {
        "p", "div", "section", "article", "header", "footer", "main", "aside",
        "ul", "ol", "li", "table", "pre", "blockquote", "figure", "h1", "h2",
        "h3", "h4", "h5", "h6", "hr", "nav"};
    size_t i;
    for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
        if (strcmp(local, blocks[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int qw_epub_is_inline_container(const char *local) {
    static const char *const inline_tags[] = {
        "a", "span", "strong", "b", "em", "i", "u", "s", "strike", "code",
        "sub", "sup", "small", "mark", "cite", "q", "abbr", "time", "dfn"};
    size_t i;
    for (i = 0; i < sizeof(inline_tags) / sizeof(inline_tags[0]); i++) {
        if (strcmp(local, inline_tags[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

static int qw_epub_add_block(QwEpub *epub, QwSection *section, QwBlockKind kind,
                             QwBlock **out) {
    QwBlock *block;
    if (epub->limits.max_blocks > 0 &&
        epub->block_count >= epub->limits.max_blocks) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    block = qw_flow_section_add_block(section, kind);
    if (block == NULL) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    epub->block_count++;
    block->has_confidence = 1;
    block->confidence = 0.9;
    *out = block;
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- inline -- */

static void qw_epub_append_run(QwEpub *epub, QwBlock *block, const char *text,
                               size_t size, uint32_t flags, const char *href,
                               double font_size) {
    QwRun *run;
    if (block == NULL || size == 0) {
        return;
    }
    run = qw_block_add_run(block);
    if (run == NULL) {
        return;
    }
    run->text = qw_arena_strndup(epub->arena, text, size);
    run->style.flags = flags;
    run->style.font_size = font_size;
    run->href = href;
    run->has_confidence = 1;
    run->confidence = 0.9;
}

static void qw_epub_walk_inline(QwEpub *epub, QwBlock *block,
                                const QwXmlNode *node, uint32_t flags,
                                const char *href, int preserve_space) {
    size_t i;
    (void)preserve_space;
    for (i = 0; i < node->child_count; i++) {
        const QwXmlNode *child = node->children[i];
        if (child->kind == QW_XML_TEXT) {
            QwBuffer buffer;
            qw_buffer_init(&buffer);
            qw_epub_append_text(&buffer, child->text, child->text_size);
            if (buffer.size > 0) {
                qw_epub_append_run(epub, block, (const char *)buffer.data,
                                   buffer.size, flags, href, 0);
            }
            qw_buffer_free(&buffer);
            continue;
        }
        if (child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "br") == 0) {
            qw_epub_append_run(epub, block, "\n", 1, flags, href, 0);
            continue;
        }
        if (strcmp(child->local, "img") == 0) {
            if (!epub->warned_image) {
                epub->warned_image = 1;
                qw_epub_warn(epub, "ebook/image_in_text",
                             "inline images inside text runs are dropped", NULL);
            }
            continue;
        }
        if (qw_epub_is_block(child->local)) {
            if (block->kind == QW_BLOCK_FOOTNOTE) {
                if (block->run_count)
                    qw_epub_append_run(epub, block, "\n", 1, flags, NULL, 0);
                qw_epub_walk_inline(epub, block, child, flags, href, preserve_space);
            }
            continue;
        }
        if (strcmp(child->local, "strong") == 0 ||
            strcmp(child->local, "b") == 0) {
            qw_epub_walk_inline(epub, block, child, flags | QW_STYLE_BOLD, href,
                                preserve_space);
            continue;
        }
        if (strcmp(child->local, "em") == 0 ||
            strcmp(child->local, "i") == 0) {
            qw_epub_walk_inline(epub, block, child, flags | QW_STYLE_ITALIC, href,
                                preserve_space);
            continue;
        }
        if (strcmp(child->local, "u") == 0) {
            qw_epub_walk_inline(epub, block, child, flags | QW_STYLE_UNDERLINE,
                                href, preserve_space);
            continue;
        }
        if (strcmp(child->local, "s") == 0 ||
            strcmp(child->local, "strike") == 0) {
            qw_epub_walk_inline(epub, block, child,
                                flags | QW_STYLE_STRIKETHROUGH, href,
                                preserve_space);
            continue;
        }
        if (strcmp(child->local, "code") == 0) {
            qw_epub_walk_inline(epub, block, child, flags | QW_STYLE_CODE, href,
                                preserve_space);
            continue;
        }
        if (strcmp(child->local, "sub") == 0) {
            qw_epub_walk_inline(epub, block, child, flags | QW_STYLE_SUBSCRIPT,
                                href, preserve_space);
            continue;
        }
        if (strcmp(child->local, "sup") == 0) {
            qw_epub_walk_inline(epub, block, child, flags | QW_STYLE_SUPERSCRIPT,
                                href, preserve_space);
            continue;
        }
        if (strcmp(child->local, "a") == 0) {
            const char *target = qw_xml_attr_any(child, "href");
            const char *resolved = NULL;
            if (target != NULL && target[0] != '\0') {
                if (strstr(target, "://") != NULL || target[0] == '#') {
                    resolved = qw_epub_strdup(epub, target);
                } else {
                    resolved = qw_epub_resolve(epub, epub->chapter_dir, target);
                }
                if (epub->chapter_path && resolved && !epub->fragment_error &&
                    !strstr(resolved, "://") &&
                    (qw_epub_token(qw_xml_attr(child, "http://www.idpf.org/2007/ops", "type"),
                                   "noteref") ||
                     qw_epub_token(qw_xml_attr_any(child, "role"), "doc-noteref"))) {
                    epub->fragment_error = qw_epub_fragment(epub, resolved, NULL, NULL);
                }
            }
            qw_epub_walk_inline(epub, block, child, flags,
                                resolved != NULL ? resolved : href,
                                preserve_space);
            continue;
        }
        if (qw_epub_is_inline_container(child->local)) {
            qw_epub_walk_inline(epub, block, child, flags, href,
                                preserve_space);
            continue;
        }
        /* Unknown elements are transparent for inline content. */
        qw_epub_walk_inline(epub, block, child, flags, href, preserve_space);
    }
}

static void qw_epub_collect_text(QwBuffer *buffer, const QwXmlNode *node) {
    size_t i;
    for (i = 0; i < node->child_count; i++) {
        const QwXmlNode *child = node->children[i];
        if (child->kind == QW_XML_TEXT && child->text != NULL) {
            qw_epub_append_text(buffer, child->text, child->text_size);
            continue;
        }
        if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "br") == 0) {
            qw_buffer_append_byte(buffer, '\n');
            continue;
        }
        if (strcmp(child->local, "img") == 0) {
            continue;
        }
        qw_epub_collect_text(buffer, child);
    }
}

static const char *qw_epub_node_text(QwEpub *epub, const QwXmlNode *node) {
    QwBuffer buffer;
    qw_buffer_init(&buffer);
    qw_epub_collect_text(&buffer, node);
    if (qw_buffer_terminate(&buffer) != QW_STATUS_OK) {
        qw_buffer_free(&buffer);
        return NULL;
    }
    {
        const char *result =
            qw_arena_strdup(epub->arena, (const char *)buffer.data);
        qw_buffer_free(&buffer);
        return result;
    }
}

static int qw_epub_node_has_text(const QwXmlNode *node) {
    size_t i;
    for (i = 0; i < node->child_count; i++) {
        const QwXmlNode *child = node->children[i];
        if (child->kind == QW_XML_TEXT && child->text != NULL) {
            const char *cursor = child->text;
            while (*cursor != '\0') {
                if (!isspace((unsigned char)*cursor)) {
                    return 1;
                }
                cursor++;
            }
            continue;
        }
        if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "img") == 0) {
            return 1;
        }
        if (qw_epub_node_has_text(child)) {
            return 1;
        }
    }
    return 0;
}

/* --------------------------------------------------------------- blocks -- */

/* Call only after the block is complete, when its run array is stable. */
static int qw_epub_index_links(QwEpub *epub, QwBlock *block) {
    size_t i;
    if (!epub->chapter_path) return QW_STATUS_OK;
    for (i = 0; i < block->run_count; ++i) {
        QwRun *run = &block->runs[i];
        const char *key = run->href;
        int status;
        if (!key || !strchr(key, '#') || strstr(key, "://")) continue;
        status = qw_epub_fragment(epub, key, NULL, run);
        if (status != QW_STATUS_OK) return status;
    }
    return QW_STATUS_OK;
}

static int qw_epub_emit_paragraph(QwEpub *epub, QwSection *section,
                                  const QwXmlNode *node,
                                  QwBlockKind kind, int heading_level) {
    QwBlock *block;
    int status;
    if (!qw_epub_node_has_text(node)) {
        return QW_STATUS_OK;
    }
    status = qw_epub_add_block(epub, section, kind, &block);
    if (status != QW_STATUS_OK) {
        return status;
    }
    if (kind == QW_BLOCK_HEADING) {
        block->heading_level = heading_level;
    }
    qw_epub_walk_inline(epub, block, node, 0, NULL, 0);
    if (epub->chapter_path) {
        const char *id = qw_xml_attr_any(node, "id");
        if (kind == QW_BLOCK_FOOTNOTE && id && *id) {
            const char *key = qw_arena_printf(epub->arena, "%s#%s", epub->chapter_path, id);
            const char *destination;
            if (!block->id) return QW_STATUS_ERR_OUT_OF_MEMORY;
            destination = qw_arena_printf(epub->arena, "#%s", block->id);
            if (!destination) return QW_STATUS_ERR_OUT_OF_MEMORY;
            status = qw_epub_fragment(epub, key, destination, NULL);
            if (status != QW_STATUS_OK) return status;
        }
    }
    if (block->run_count == 0) {
        /* Empty paragraphs carry no content; keep the document compact. */
        block->kind = QW_BLOCK_PARAGRAPH;
        block->run_count = 0;
    }
    return qw_epub_index_links(epub, block);
}

static int qw_epub_is_list(const QwXmlNode *node) {
    return node->kind == QW_XML_ELEMENT && node->local &&
           (!strcmp(node->local, "ul") || !strcmp(node->local, "ol"));
}

static int qw_epub_emit_list(QwEpub *epub, QwSection *section,
                             const QwXmlNode *list, size_t level, int ordered) {
    size_t i;
    size_t ordinal = 0;
    for (i = 0; i < list->child_count; i++) {
        const QwXmlNode *item = list->children[i];
        QwBlock *block;
        size_t k;
        int status;
        if (item->kind != QW_XML_ELEMENT || item->local == NULL ||
            strcmp(item->local, "li") != 0) {
            continue;
        }
        ordinal++;
        status = qw_epub_add_block(epub, section, QW_BLOCK_LIST, &block);
        if (status != QW_STATUS_OK) {
            return status;
        }
        block->list.kind = ordered ? QW_LIST_ORDERED : QW_LIST_UNORDERED;
        block->list.level = level + 1;
        block->list.marker = ordered ? "1." : "-";
        block->list.ordinal = ordinal;
        for (k = 0; k < item->child_count; k++) {
            const QwXmlNode *child = item->children[k];
            if (qw_epub_is_list(child)) continue;
            /* Discard indentation around nested lists, never spaces between
             * adjacent inline elements. Visit the element itself for links. */
            if (child->kind == QW_XML_TEXT && child->text &&
                ((k && qw_epub_is_list(item->children[k-1])) ||
                 (k+1 < item->child_count && qw_epub_is_list(item->children[k+1]))) &&
                strspn(child->text, " \t\r\n") == child->text_size) continue;
            if (child->kind == QW_XML_ELEMENT && child->local &&
                qw_epub_is_block(child->local)) {
                qw_epub_walk_inline(epub, block, child, 0, NULL, 0);
            } else {
                QwXmlNode span = {0};
                span.children = &item->children[k];
                span.child_count = 1;
                qw_epub_walk_inline(epub, block, &span, 0, NULL, 0);
            }
        }
        if (!block->run_count) block->kind = QW_BLOCK_PARAGRAPH;
        status = qw_epub_index_links(epub, block);
        if (status != QW_STATUS_OK) return status;
        /* Appending children may relocate the builder's block array. */
        for (k = 0; k < item->child_count; k++) {
            const QwXmlNode *child = item->children[k];
            if (qw_epub_is_list(child)) {
                status = qw_epub_emit_list(epub, section, child, level + 1,
                                           strcmp(child->local, "ol") == 0);
                if (status != QW_STATUS_OK) {
                    return status;
                }
            }
        }
    }
    return QW_STATUS_OK;
}

static size_t qw_epub_table_row_count(const QwXmlNode *table) {
    size_t count = 0;
    size_t i;
    for (i = 0; i < table->child_count; i++) {
        const QwXmlNode *child = table->children[i];
        size_t k;
        if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "tr") == 0) {
            count++;
            continue;
        }
        if (strcmp(child->local, "thead") == 0 ||
            strcmp(child->local, "tbody") == 0 ||
            strcmp(child->local, "tfoot") == 0) {
            for (k = 0; k < child->child_count; k++) {
                const QwXmlNode *row = child->children[k];
                if (row->kind == QW_XML_ELEMENT && row->local != NULL &&
                    strcmp(row->local, "tr") == 0) {
                    count++;
                }
            }
        }
    }
    return count;
}

static int qw_epub_emit_table_row(QwEpub *epub, QwBlock *block,
                                  const QwXmlNode *row, size_t row_index,
                                  size_t columns, int header_row) {
    size_t column = 0;
    size_t k;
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
            target->text = qw_epub_node_text(epub, cell);
            target->is_header = header_row;
        }
        column++;
    }
    return QW_STATUS_OK;
}

static int qw_epub_emit_table(QwEpub *epub, QwSection *section,
                              const QwXmlNode *table) {
    size_t rows = 0;
    size_t columns = 0;
    size_t i;
    size_t row_index = 0;
    size_t direct_row = 0;
    int has_header = 0;
    QwBlock *block;
    int status;
    rows = qw_epub_table_row_count(table);
    for (i = 0; i < table->child_count; i++) {
        const QwXmlNode *row = table->children[i];
        size_t k;
        size_t cell_count = 0;
        if (row->kind != QW_XML_ELEMENT || row->local == NULL) {
            continue;
        }
        if (strcmp(row->local, "tr") == 0) {
            for (k = 0; k < row->child_count; k++) {
                const QwXmlNode *cell = row->children[k];
                if (cell->kind == QW_XML_ELEMENT && cell->local != NULL &&
                    (strcmp(cell->local, "td") == 0 ||
                     strcmp(cell->local, "th") == 0)) {
                    cell_count++;
                    if (direct_row == 0 && strcmp(cell->local, "th") == 0) {
                        has_header = 1;
                    }
                }
            }
            if (cell_count > columns) {
                columns = cell_count;
            }
            direct_row++;
            continue;
        }
        if (strcmp(row->local, "thead") == 0) {
            has_header = 1;
            for (k = 0; k < row->child_count; k++) {
                const QwXmlNode *inner = row->children[k];
                size_t c;
                if (inner->kind != QW_XML_ELEMENT || inner->local == NULL ||
                    strcmp(inner->local, "tr") != 0) {
                    continue;
                }
                cell_count = 0;
                for (c = 0; c < inner->child_count; c++) {
                    const QwXmlNode *cell = inner->children[c];
                    if (cell->kind == QW_XML_ELEMENT && cell->local != NULL &&
                        (strcmp(cell->local, "td") == 0 ||
                         strcmp(cell->local, "th") == 0)) {
                        cell_count++;
                    }
                }
                if (cell_count > columns) {
                    columns = cell_count;
                }
            }
        }
    }
    if (rows == 0 || columns == 0) {
        return QW_STATUS_OK;
    }
    status = qw_epub_add_block(epub, section, QW_BLOCK_TABLE, &block);
    if (status != QW_STATUS_OK) {
        return status;
    }
    if (qw_block_init_table(block, rows, columns, has_header) != QW_STATUS_OK) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    (void)epub;
    for (i = 0; i < table->child_count; i++) {
        const QwXmlNode *row = table->children[i];
        size_t k;
        if (row->kind != QW_XML_ELEMENT || row->local == NULL) {
            continue;
        }
        if (strcmp(row->local, "tr") == 0) {
            qw_epub_emit_table_row(epub, block, row, row_index, columns,
                                   block->table.has_header && row_index == 0);
            row_index++;
            continue;
        }
        if (strcmp(row->local, "thead") == 0 ||
            strcmp(row->local, "tbody") == 0 ||
            strcmp(row->local, "tfoot") == 0) {
            for (k = 0; k < row->child_count; k++) {
                const QwXmlNode *inner = row->children[k];
                if (inner->kind == QW_XML_ELEMENT && inner->local != NULL &&
                    strcmp(inner->local, "tr") == 0) {
                    qw_epub_emit_table_row(
                        epub, block, inner, row_index, columns,
                        block->table.has_header && row_index == 0);
                    row_index++;
                }
            }
        }
    }
    return QW_STATUS_OK;
}

static int qw_epub_embed_image(QwEpub *epub, QwImage *image) {
    const QwZipEntry *entry;
    QwBuffer buffer;
    QwError error;
    uint8_t *copy;
    if (epub->zip == NULL || image->href == NULL) {
        return 0;
    }
    entry = qw_zip_find(epub->zip, image->href);
    if (entry == NULL && image->href[0] == '/') {
        entry = qw_zip_find(epub->zip, image->href + 1);
    }
    if (entry == NULL) {
        return 0;
    }
    qw_buffer_init(&buffer);
    qw_error_clear(&error);
    if (qw_zip_read(epub->zip, entry, &buffer, &error) != QW_STATUS_OK ||
        buffer.size == 0u) {
        qw_buffer_free(&buffer);
        return 0;
    }
    copy = (uint8_t *)qw_arena_alloc(epub->arena, buffer.size, 1);
    if (copy == NULL) {
        qw_buffer_free(&buffer);
        return 0;
    }
    memcpy(copy, buffer.data, buffer.size);
    image->data = copy;
    image->size = buffer.size;
    qw_buffer_free(&buffer);
    return 1;
}

static int qw_epub_emit_figure(QwEpub *epub, QwSection *section,
                               const QwXmlNode *figure) {
    const QwXmlNode *img = NULL;
    const QwXmlNode *caption = NULL;
    size_t i;
    const char *src;
    QwBlock *block;
    QwImage image;
    int status;
    for (i = 0; i < figure->child_count; i++) {
        const QwXmlNode *child = figure->children[i];
        if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
            continue;
        }
        if (strcmp(child->local, "img") == 0 && img == NULL) {
            img = child;
        } else if (strcmp(child->local, "figcaption") == 0 && caption == NULL) {
            caption = child;
        } else if (strcmp(child->local, "img") != 0 && img == NULL) {
            img = child; /* nested pictures */
        }
    }
    if (img == NULL) {
        return QW_STATUS_OK;
    }
    if (img->local != NULL && strcmp(img->local, "img") != 0) {
        const QwXmlNode *nested =
            qw_xml_child_any(img, "img");
        if (nested != NULL) {
            img = nested;
        }
    }
    src = qw_xml_attr_any(img, "src");
    if (src == NULL) {
        return QW_STATUS_OK;
    }
    memset(&image, 0, sizeof(image));
    image.href = qw_epub_resolve(epub, epub->chapter_dir, src);
    {
        const char *slash = strrchr(src, '/');
        image.name = qw_epub_strdup(epub, slash != NULL ? slash + 1 : src);
        {
            size_t length = strlen(src);
            if (length > 4 && strcmp(src + length - 4, ".png") == 0) {
                image.media_type = qw_epub_strdup(epub, "image/png");
            } else if (length > 4 &&
                       (strcmp(src + length - 4, ".jpg") == 0 ||
                        strcmp(src + length - 4, ".jpeg") == 0)) {
                image.media_type = qw_epub_strdup(epub, "image/jpeg");
            } else if (length > 5 && strcmp(src + length - 5, ".gif") == 0) {
                image.media_type = qw_epub_strdup(epub, "image/gif");
            }
        }
    }
    {
        const char *alt = qw_xml_attr_any(img, "alt");
        if (alt != NULL && alt[0] != '\0') {
            image.alt = qw_epub_strdup(epub, alt);
        }
    }
    if (!qw_epub_embed_image(epub, &image) && !epub->warned_image) {
        epub->warned_image = 1;
        qw_epub_warn(epub, "ebook/image_not_extracted",
                     "an image referenced by the package could not be read",
                     NULL);
    }
    status = qw_epub_add_block(epub, section, QW_BLOCK_FIGURE, &block);
    if (status != QW_STATUS_OK) {
        return status;
    }
    {
        const char *caption_text =
            caption != NULL ? qw_epub_node_text(epub, caption) : NULL;
        if (qw_block_set_figure(block, &image, caption_text) != QW_STATUS_OK) {
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
    }
    return QW_STATUS_OK;
}

static int qw_epub_emit_code(QwEpub *epub, QwSection *section,
                             const QwXmlNode *pre) {
    QwBlock *block;
    int status = qw_epub_add_block(epub, section, QW_BLOCK_CODE, &block);
    const QwXmlNode *code;
    if (status != QW_STATUS_OK) {
        return status;
    }
    code = qw_xml_child_any(pre, "code");
    {
        const QwXmlNode *source = code != NULL ? code : pre;
        const char *class_name =
            qw_xml_attr_any(code != NULL ? code : pre, "class");
        size_t i;
        if (class_name != NULL) {
            const char *prefix = "language-";
            if (strncmp(class_name, prefix, strlen(prefix)) == 0) {
                block->language =
                    qw_epub_strdup(epub, class_name + strlen(prefix));
            }
        }
        for (i = 0; i < source->child_count; i++) {
            const QwXmlNode *child = source->children[i];
            if (child->kind == QW_XML_TEXT && child->text != NULL) {
                qw_epub_append_run(epub, block, child->text, child->text_size,
                                   QW_STYLE_CODE, NULL, 0);
            } else if (child->kind == QW_XML_ELEMENT && child->local != NULL &&
                       strcmp(child->local, "br") == 0) {
                qw_epub_append_run(epub, block, "\n", 1, QW_STYLE_CODE, NULL, 0);
            }
        }
    }
    return QW_STATUS_OK;
}

static int qw_epub_emit_quote(QwEpub *epub, QwSection *section,
                              const QwXmlNode *quote) {
    QwBlock *block;
    int status = qw_epub_add_block(epub, section, QW_BLOCK_QUOTE, &block);
    if (status != QW_STATUS_OK) {
        return status;
    }
    qw_epub_walk_inline(epub, block, quote, 0, NULL, 0);
    return QW_STATUS_OK;
}

static int qw_epub_walk_blocks(QwEpub *epub, QwSection *section,
                               const QwXmlNode *node);

static int qw_epub_walk_child(QwEpub *epub, QwSection *section,
                              const QwXmlNode *child) {
    int status = QW_STATUS_OK;
    if (child->kind != QW_XML_ELEMENT || child->local == NULL) {
        return QW_STATUS_OK;
    }
    if (strcmp(child->local, "h1") == 0) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_HEADING, 1);
    }
    if (strcmp(child->local, "h2") == 0) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_HEADING, 2);
    }
    if (strcmp(child->local, "h3") == 0) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_HEADING, 3);
    }
    if (strcmp(child->local, "h4") == 0) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_HEADING, 4);
    }
    if (strcmp(child->local, "h5") == 0) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_HEADING, 5);
    }
    if (strcmp(child->local, "h6") == 0) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_HEADING, 6);
    }
    if (strcmp(child->local, "p") == 0) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_PARAGRAPH,
                                      0);
    }
    if (strcmp(child->local, "ul") == 0) {
        return qw_epub_emit_list(epub, section, child, 0, 0);
    }
    if (strcmp(child->local, "ol") == 0) {
        return qw_epub_emit_list(epub, section, child, 0, 1);
    }
    if (strcmp(child->local, "table") == 0) {
        return qw_epub_emit_table(epub, section, child);
    }
    if (strcmp(child->local, "pre") == 0) {
        return qw_epub_emit_code(epub, section, child);
    }
    if (strcmp(child->local, "blockquote") == 0) {
        return qw_epub_emit_quote(epub, section, child);
    }
    if (strcmp(child->local, "figure") == 0) {
        return qw_epub_emit_figure(epub, section, child);
    }
    if (strcmp(child->local, "img") == 0) {
        return qw_epub_emit_figure(epub, section, child);
    }
    if (strcmp(child->local, "hr") == 0) {
        QwBlock *block;
        return qw_epub_add_block(epub, section, QW_BLOCK_HR, &block);
    }
    if (strcmp(child->local, "aside") == 0 &&
        (qw_epub_token(qw_xml_attr(child, "http://www.idpf.org/2007/ops", "type"), "footnote") ||
         qw_epub_token(qw_xml_attr_any(child, "role"), "doc-footnote") ||
         qw_epub_token(qw_xml_attr_any(child, "class"), "footnote"))) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_FOOTNOTE, 0);
    }
    if (strcmp(child->local, "div") == 0 ||
        strcmp(child->local, "section") == 0 ||
        strcmp(child->local, "article") == 0 ||
        strcmp(child->local, "header") == 0 ||
        strcmp(child->local, "footer") == 0 ||
        strcmp(child->local, "main") == 0 ||
        strcmp(child->local, "aside") == 0 ||
        strcmp(child->local, "nav") == 0 ||
        strcmp(child->local, "body") == 0) {
        return qw_epub_walk_blocks(epub, section, child);
    }
    if (qw_epub_is_inline_container(child->local)) {
        return qw_epub_emit_paragraph(epub, section, child, QW_BLOCK_PARAGRAPH,
                                      0);
    }
    return status;
}

static int qw_epub_walk_blocks(QwEpub *epub, QwSection *section,
                               const QwXmlNode *node) {
    size_t i;
    for (i = 0; i < node->child_count; i++) {
        const QwXmlNode *child = node->children[i];
        int status = qw_epub_walk_child(epub, section, child);
        if (status != QW_STATUS_OK) {
            return status;
        }
    }
    return QW_STATUS_OK;
}

/* ------------------------------------------------------------- metadata -- */

static const QwXmlNode *qw_epub_metadata_node(QwEpub *epub,
                                              const QwXmlNode *package) {
    size_t i;
    (void)epub;
    for (i = 0; i < package->child_count; i++) {
        const QwXmlNode *child = package->children[i];
        if (child->kind == QW_XML_ELEMENT && child->local != NULL &&
            strcmp(child->local, "metadata") == 0) {
            return child;
        }
    }
    return NULL;
}

static void qw_epub_metadata(QwEpub *epub, const QwXmlNode *package) {
    const QwXmlNode *metadata = qw_epub_metadata_node(epub, package);
    QwMetadata *target = qw_document_builder_metadata(epub->builder);
    if (metadata == NULL || target == NULL) {
        return;
    }
    {
        const QwXmlNode *node = qw_xml_child_any(metadata, "title");
        if (node != NULL) {
            target->title = qw_epub_strdup(
                epub, qw_xml_text(epub->opf_doc, node));
        }
        node = qw_xml_child_any(metadata, "creator");
        if (node != NULL) {
            target->author = qw_epub_strdup(epub, qw_xml_text(epub->opf_doc, node));
        }
        node = qw_xml_child_any(metadata, "language");
        if (node != NULL) {
            target->language = qw_epub_strdup(epub, qw_xml_text(epub->opf_doc, node));
        }
        node = qw_xml_child_any(metadata, "subject");
        if (node != NULL) {
            target->subject = qw_epub_strdup(epub, qw_xml_text(epub->opf_doc, node));
        }
        node = qw_xml_child_any(metadata, "description");
        if (node != NULL && target->subject == NULL) {
            target->subject = qw_epub_strdup(epub, qw_xml_text(epub->opf_doc, node));
        }
    }
}

/* ---------------------------------------------------------------- repair --- */

static void qw_epub_strip_tags(QwBuffer *out, const char *start, size_t size) {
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

static int qw_epub_salvage_chapter(QwEpub *epub, QwSection *section,
                                   const char *path) {
    const QwZipEntry *entry = qw_zip_find(epub->zip, path);
    QwBuffer raw;
    QwBuffer text;
    QwBlock *block;
    const char *start;
    if (entry == NULL) {
        return 0;
    }
    qw_buffer_init(&raw);
    if (qw_zip_read(epub->zip, entry, &raw, NULL) != QW_STATUS_OK) {
        qw_buffer_free(&raw);
        return 0;
    }
    start = (const char *)raw.data;
    qw_buffer_init(&text);
    qw_epub_strip_tags(&text, start, raw.size);
    if (qw_buffer_terminate(&text) != QW_STATUS_OK || text.size == 0) {
        qw_buffer_free(&raw);
        qw_buffer_free(&text);
        return 0;
    }
    if (qw_epub_add_block(epub, section, QW_BLOCK_PARAGRAPH, &block) !=
        QW_STATUS_OK) {
        qw_buffer_free(&raw);
        qw_buffer_free(&text);
        return 0;
    }
    qw_epub_append_run(epub, block, (const char *)text.data, text.size, 0,
                       NULL, 0);
    if (epub->report != NULL) {
        qw_report_add_warning(epub->report, "ebook/salvage_chapter",
                       "salvaged text from an unparsable chapter", path);
        qw_report_add_repair_action(
            epub->report, QW_REPAIR_R2, QW_DAMAGE_STRUCTURE,
            "ebook/salvage_chapter",
            "salvaged text from an unparsable chapter", 0.5, 1);
    }
    qw_buffer_free(&raw);
    qw_buffer_free(&text);
    return 1;
}

/* ---------------------------------------------------------------- read --- */

/* R3: rebuild the spine from chapter files when the OPF is unusable. */
static int qw_epub_read_orphan_chapters(QwEpub *epub, QwDocumentBuilder *builder,
                                       QwReport *report, size_t *chapters_out) {
    QwSection *section;
    size_t entry_index;
    size_t chapters = 0;
    section = qw_builder_add_flow_section(builder);
    if (section == NULL) {
        return QW_STATUS_ERR_INTERNAL;
    }
    for (entry_index = 0; entry_index < qw_zip_entry_count(epub->zip);
         entry_index++) {
        const QwZipEntry *entry = qw_zip_entry_at(epub->zip, entry_index);
        size_t name_length;
        QwXmlDoc *chapter;
        const QwXmlNode *root;
        const QwXmlNode *body;
        int status;
        if (entry == NULL || entry->name == NULL) {
            continue;
        }
        name_length = strlen(entry->name);
        if (name_length < 6 ||
            (strcmp(entry->name + name_length - 5, ".html") != 0 &&
             strcmp(entry->name + name_length - 6, ".xhtml") != 0)) {
            continue;
        }
        epub->chapter_dir = qw_epub_dirname(epub, entry->name);
        chapter = qw_epub_load_xml(epub, entry->name);
        if (chapter == NULL) {
            if (qw_epub_salvage_chapter(epub, section, entry->name)) {
                chapters++;
            }
            continue;
        }
        root = qw_xml_root(chapter);
        body = NULL;
        if (root != NULL) {
            if (root->local != NULL && strcmp(root->local, "body") == 0) {
                body = root;
            } else {
                body = qw_xml_child_any(root, "body");
            }
        }
        if (body == NULL) {
            continue;
        }
        status = qw_epub_walk_blocks(epub, section, body);
        if (status != QW_STATUS_OK) {
            return status;
        }
        chapters++;
    }
    if (chapters == 0) {
        return QW_STATUS_ERR_FORMAT;
    }
    if (report != NULL) {
        char detail[128];
        snprintf(detail, sizeof(detail),
                 "rebuilt the spine from %llu orphan chapter part(s)",
                 (unsigned long long)chapters);
        qw_report_add_warning(report, "ebook/opf_rebuilt", detail, NULL);
        qw_report_add_repair_action(report, QW_REPAIR_R3, QW_DAMAGE_STRUCTURE,
                                    "ebook/rebuild_opf", detail, 0.7, 1);
    }
    *chapters_out = chapters;
    return QW_STATUS_OK;
}

static int qw_epub_read(const QwProvider *provider, QwSource *source,
                        const QwReadOptions *options,
                        QwDocumentBuilder *builder, QwReport *report) {
    QwEpub epub;
    QwLimits limits;
    QwBuffer buffer;
    QwError error;
    QwXmlDoc *container = NULL;
    QwXmlDoc *opf;
    char *opf_path = NULL;
    const QwXmlNode *package;
    const QwXmlNode *manifest;
    const QwXmlNode *spine;
    QwEpubItem *items = NULL;
    size_t item_count = 0;
    QwEpubItemRef *spine_refs = NULL;
    size_t spine_count = 0;
    int repair_level = QW_REPAIR_NONE;
    int status;
    size_t i;
    size_t chapters = 0;

    (void)provider;
    memset(&epub, 0, sizeof(epub));
    epub.arena = qw_document_builder_arena(builder);
    epub.builder = builder;
    epub.report = report;
    qw_limits_init(&limits);
    if (options != NULL) {
        limits = options->limits;
        repair_level = options->repair_level;
    }
    qw_limits_apply_defaults(&limits);
    epub.limits = limits;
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
    epub.zip = qw_zip_open(epub.arena, buffer.data, buffer.size, &limits, &error);
    if (epub.zip == NULL) {
        qw_buffer_free(&buffer);
        if (report != NULL) {
            qw_report_set_error(report, &error);
        }
        return qw_error_is_set(&error) ? (QwStatus)error.status
                                       : QW_STATUS_ERR_FORMAT;
    }
    {
        const QwZipEntry *entry = qw_zip_find(epub.zip, "mimetype");
        QwBuffer mime;
        qw_buffer_init(&mime);
        if (entry != NULL &&
            qw_zip_read(epub.zip, entry, &mime, NULL) == QW_STATUS_OK) {
            if (mime.size < 20 ||
                memcmp(mime.data, "application/epub+zip", 20) != 0) {
                qw_buffer_free(&mime);
                qw_buffer_free(&buffer);
                return qw_epub_set_error(&epub, QW_STATUS_ERR_FORMAT,
                                         "ebook/not_epub",
                                         "the package mimetype is not an EPUB book",
                                         "mimetype");
            }
        }
        qw_buffer_free(&mime);
    }
    container = qw_epub_load_xml(&epub, "META-INF/container.xml");
    if (container == NULL && repair_level >= QW_REPAIR_R1) {
        for (i = 0; i < qw_zip_entry_count(epub.zip); i++) {
            const QwZipEntry *entry = qw_zip_entry_at(epub.zip, i);
            size_t length;
            if (entry == NULL || entry->name == NULL) {
                continue;
            }
            length = strlen(entry->name);
            if (length > 4 && strcmp(entry->name + length - 4, ".opf") == 0) {
                opf_path = qw_epub_strdup(&epub, entry->name);
                if (report != NULL) {
                    qw_report_add_repair_action(
                        report, QW_REPAIR_R1, QW_DAMAGE_STRUCTURE,
                        "ebook/recover_opf",
                        "recovered the OPF package by scanning the archive", 0.8,
                        1);
                }
                qw_epub_warn(&epub, "ebook/container_missing",
                             "the container was missing; the OPF was found by scanning",
                             entry->name);
                break;
            }
        }
    } else if (container != NULL) {
        const QwXmlNode *root = qw_xml_root(container);
        const QwXmlNode *rootfiles =
            root != NULL ? qw_xml_child_any(root, "rootfiles") : NULL;
        if (rootfiles != NULL) {
            size_t k;
            for (k = 0; k < rootfiles->child_count; k++) {
                const QwXmlNode *rootfile = rootfiles->children[k];
                const char *full_path;
                if (rootfile->kind != QW_XML_ELEMENT ||
                    rootfile->local == NULL ||
                    strcmp(rootfile->local, "rootfile") != 0) {
                    continue;
                }
                full_path = qw_xml_attr_any(rootfile, "full-path");
                if (full_path != NULL) {
                    opf_path = qw_epub_strdup(&epub, full_path);
                    break;
                }
            }
        }
    }
    if (opf_path == NULL) {
        if (repair_level >= QW_REPAIR_R3 &&
            qw_epub_read_orphan_chapters(&epub, builder, report, &chapters) ==
                QW_STATUS_OK) {
            qw_buffer_free(&buffer);
            return QW_STATUS_OK;
        }
        qw_buffer_free(&buffer);
        return qw_epub_set_error(&epub, QW_STATUS_ERR_FORMAT,
                                 "ebook/not_epub",
                                 "the package has no container/rootfile OPF path",
                                 "META-INF/container.xml");
    }
    epub.opf_dir = qw_epub_dirname(&epub, opf_path);
    opf = qw_epub_load_xml(&epub, opf_path);
    if (opf == NULL) {
        if (repair_level >= QW_REPAIR_R3 &&
            qw_epub_read_orphan_chapters(&epub, builder, report, &chapters) ==
                QW_STATUS_OK) {
            qw_buffer_free(&buffer);
            return QW_STATUS_OK;
        }
        qw_buffer_free(&buffer);
        return qw_epub_set_error(&epub, QW_STATUS_ERR_FORMAT,
                                 "ebook/opf_malformed",
                                 "the OPF package could not be parsed", opf_path);
    }
    epub.opf_doc = opf;
    package = qw_xml_root(opf);
    manifest = package != NULL ? qw_xml_child_any(package, "manifest") : NULL;
    spine = package != NULL ? qw_xml_child_any(package, "spine") : NULL;
    if (spine == NULL) {
        qw_buffer_free(&buffer);
        return qw_epub_set_error(&epub, QW_STATUS_ERR_FORMAT,
                                 "ebook/opf_malformed",
                                 "the OPF package has no spine", opf_path);
    }
    if (manifest != NULL) {
        for (i = 0; i < manifest->child_count; i++) {
            const QwXmlNode *item = manifest->children[i];
            QwEpubItem *grown;
            if (item->kind != QW_XML_ELEMENT || item->local == NULL ||
                strcmp(item->local, "item") != 0) {
                continue;
            }
            grown = (QwEpubItem *)qw_arena_alloc(
                epub.arena, (item_count + 1u) * sizeof(QwEpubItem),
                sizeof(void *));
            if (grown == NULL) {
                qw_buffer_free(&buffer);
                return QW_STATUS_ERR_OUT_OF_MEMORY;
            }
            if (items != NULL && item_count > 0) {
                memcpy(grown, items, item_count * sizeof(QwEpubItem));
            }
            grown[item_count].id =
                qw_epub_strdup(&epub, qw_xml_attr_any(item, "id"));
            grown[item_count].href =
                qw_epub_strdup(&epub, qw_xml_attr_any(item, "href"));
            grown[item_count].media_type = qw_epub_strdup(
                &epub, qw_xml_attr_any(item, "media-type"));
            grown[item_count].properties = qw_epub_strdup(
                &epub, qw_xml_attr_any(item, "properties"));
            items = grown;
            item_count++;
        }
    }
    for (i = 0; i < spine->child_count; i++) {
        const QwXmlNode *ref = spine->children[i];
        QwEpubItemRef *grown;
        const char *linear;
        if (ref->kind != QW_XML_ELEMENT || ref->local == NULL ||
            strcmp(ref->local, "itemref") != 0) {
            continue;
        }
        linear = qw_xml_attr_any(ref, "linear");
        grown = (QwEpubItemRef *)qw_arena_alloc(
            epub.arena, (spine_count + 1u) * sizeof(QwEpubItemRef),
            sizeof(void *));
        if (grown == NULL) {
            qw_buffer_free(&buffer);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        if (spine_refs != NULL && spine_count > 0) {
            memcpy(grown, spine_refs, spine_count * sizeof(QwEpubItemRef));
        }
        grown[spine_count].idref =
            qw_epub_strdup(&epub, qw_xml_attr_any(ref, "idref"));
        grown[spine_count].linear =
            linear == NULL || strcmp(linear, "no") != 0;
        spine_refs = grown;
        spine_count++;
    }
    qw_epub_metadata(&epub, package);
    qw_document_builder_set_provenance_confidence(builder, 0.9, 1);
    {
        QwSection *section = qw_builder_add_flow_section(builder);
        if (section == NULL) {
            qw_buffer_free(&buffer);
            return QW_STATUS_ERR_INTERNAL;
        }
        for (i = 0; i < spine_count; i++) {
            const QwEpubItem *item = NULL;
            size_t k;
            char *path;
            QwXmlDoc *chapter;
            const QwXmlNode *root;
            const QwXmlNode *body;
            if (!spine_refs[i].linear) {
                continue;
            }
            for (k = 0; k < item_count; k++) {
                if (strcmp(items[k].id, spine_refs[i].idref) == 0) {
                    item = &items[k];
                    break;
                }
            }
            if (item == NULL || item->href == NULL) {
                qw_epub_warn(&epub, "ebook/chapter_missing",
                             "a spine item has no manifest entry", NULL);
                continue;
            }
            if (item->media_type != NULL &&
                strcmp(item->media_type, "application/xhtml+xml") != 0 &&
                strcmp(item->media_type, "text/html") != 0) {
                continue;
            }
            path = qw_epub_resolve(&epub, epub.opf_dir, item->href);
            if (path == NULL) {
                continue;
            }
            chapter = qw_epub_load_xml(&epub, path);
            if (chapter == NULL) {
                qw_epub_warn(&epub, "ebook/chapter_missing",
                             "a chapter part could not be parsed", path);
                if (repair_level >= QW_REPAIR_R2) {
                    epub.chapter_dir = qw_epub_dirname(&epub, path);
                    if (qw_epub_salvage_chapter(&epub, section, path)) {
                        chapters++;
                    }
                }
                continue;
            }
            epub.chapter_dir = qw_epub_dirname(&epub, path);
            root = qw_xml_root(chapter);
            body = NULL;
            if (root != NULL) {
                if (root->local != NULL && strcmp(root->local, "body") == 0) {
                    body = root;
                } else {
                    body = qw_xml_child_any(root, "body");
                }
            }
            if (body == NULL) {
                qw_epub_warn(&epub, "ebook/chapter_malformed",
                             "a chapter has no body", path);
                continue;
            }
            epub.chapter_path = path;
            status = qw_epub_walk_blocks(&epub, section, body);
            if (status == QW_STATUS_OK) status = epub.fragment_error;
            if (status != QW_STATUS_OK) {
                qw_buffer_free(&buffer);
                return status;
            }
            chapters++;
        }
    }
    qw_buffer_free(&buffer);
    qw_epub_bind_notes(&epub);
    if (chapters == 0 && epub.zip_error_status == QW_STATUS_ERR_RESOURCE_LIMIT) {
        qw_error_set(&error, QW_STATUS_ERR_RESOURCE_LIMIT,
                     "ebook/zip_budget",
                     "a ZIP entry exceeds the configured resource limit");
        if (report != NULL) {
            qw_report_set_error(report, &error);
        }
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    if (chapters == 0) {
        return qw_epub_set_error(&epub, QW_STATUS_ERR_FORMAT,
                                 "ebook/epub_no_chapters",
                                 "the book has no readable spine chapters", NULL);
    }
    return QW_STATUS_OK;
}

/* ------------------------------------------------------------ provider --- */

static const char *const qw_epub_formats[] = {"epub"};
static const QwExtension qw_epub_extensions[] = {{".epub", "epub"}};
static const char *const qw_epub_oracles[] = {"epubcheck", "pandoc"};
static const char *const qw_epub_targets[] = {"epub"};

static const QwProvider qw_epub_provider_descriptor = {
    "epub",
    "1",
    qw_epub_formats,
    1,
    qw_epub_extensions,
    1,
    {QW_VIEW_MASK(QW_VIEW_FLOW), QW_TIER_T1, QW_QUALITY_A,
     QW_REPAIR_MASK_R1 | QW_REPAIR_MASK_R2 | QW_REPAIR_MASK_R3, qw_epub_read},
    {qw_epub_targets, 1, QW_VIEW_MASK(QW_VIEW_FLOW),
     QW_VIEW_MASK(QW_VIEW_FLOW),
     QW_FEATURE_TEXT | QW_FEATURE_STYLE | QW_FEATURE_TABLE | QW_FEATURE_IMAGE |
         QW_FEATURE_LINK | QW_FEATURE_METADATA,
     QW_TIER_T1, QW_QUALITY_A, qw_epub_write},
    {0, 0, 0, 0, 0, 0, 0},
    {"corpus/quirewise-ebook/epub@1.0", qw_epub_oracles, 2, "reports/quirewise-ebook/epub.json"},
    NULL,
    0};

const QwProvider *quirewise_epub_provider(void) {
    return &qw_epub_provider_descriptor;
}
