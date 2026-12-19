#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quirewise/ebook/ebook.h"
#include "ebook_internal.h"

/* ------------------------------------------------------------ constants -- */

#define QW_MOBI_COMPRESSION_NONE 1
#define QW_MOBI_COMPRESSION_PALMDOC 2
#define QW_MOBI_COMPRESSION_HUFFCDIC 17480
#define QW_MOBI_TEXT_RECORD_SIZE 4096u

/* --------------------------------------------------------------- model --- */

typedef struct QwMobiImage {
    const unsigned char *data;
    size_t size;
    const char *media_type;
} QwMobiImage;

typedef struct QwMobi {
    QwArena *arena;
    QwDocumentBuilder *builder;
    QwReport *report;
    QwLimits limits;
    QwSection *section;
    QwBlock *block;
    QwBlock *table;
    size_t block_index;
    int pending;
    QwBlockKind pending_kind;
    int pending_heading;
    int pending_level;
    int pending_ordered;
    QwBuffer text;
    uint32_t flags;
    const char *href;
    int list_level;
    int ordered;
    int in_pre;
    int in_style;
    size_t block_count;
    size_t table_row;
    int warned_image;
    QwMobiImage *images;
    size_t image_count;
} QwMobi;

/* --------------------------------------------------------------- utils --- */

static char *qw_mobi_strdup(QwMobi *mobi, const char *text) {
    return qw_arena_strdup(mobi->arena, text);
}

static int qw_mobi_set_error(QwMobi *mobi, QwStatus status, const char *code,
                             const char *message, const char *location) {
    QwError error;
    qw_error_set(&error, status, code, message);
    if (location != NULL) {
        qw_error_set_location(&error, location);
    }
    if (mobi->report != NULL) {
        qw_report_set_error(mobi->report, &error);
    }
    return status;
}

static void qw_mobi_warn(QwMobi *mobi, const char *code, const char *message,
                         const char *location) {
    if (mobi->report != NULL) {
        qw_report_add_warning(mobi->report, code, message, location);
    }
}

static uint32_t qw_mobi_be32(const unsigned char *data) {
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | data[3];
}

static uint16_t qw_mobi_be16(const unsigned char *data) {
    return (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
}

static void qw_mobi_utf8_codepoint(QwBuffer *buffer, uint32_t code) {
    if (code < 0x80u) {
        qw_buffer_append_byte(buffer, (char)code);
    } else if (code < 0x800u) {
        qw_buffer_append_byte(buffer, (char)(0xC0u | (code >> 6)));
        qw_buffer_append_byte(buffer, (char)(0x80u | (code & 0x3Fu)));
    } else if (code < 0x10000u) {
        qw_buffer_append_byte(buffer, (char)(0xE0u | (code >> 12)));
        qw_buffer_append_byte(buffer, (char)(0x80u | ((code >> 6) & 0x3Fu)));
        qw_buffer_append_byte(buffer, (char)(0x80u | (code & 0x3Fu)));
    } else {
        qw_buffer_append_byte(buffer, (char)(0xF0u | (code >> 18)));
        qw_buffer_append_byte(buffer, (char)(0x80u | ((code >> 12) & 0x3Fu)));
        qw_buffer_append_byte(buffer, (char)(0x80u | ((code >> 6) & 0x3Fu)));
        qw_buffer_append_byte(buffer, (char)(0x80u | (code & 0x3Fu)));
    }
}

static void qw_mobi_decode_cp1252(QwBuffer *out, const unsigned char *data,
                                  size_t size) {
    static const uint16_t high[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
    size_t i;
    for (i = 0; i < size; i++) {
        unsigned char c = data[i];
        if (c >= 0x80 && c <= 0x9F) {
            qw_mobi_utf8_codepoint(out, high[c - 0x80]);
        } else {
            qw_mobi_utf8_codepoint(out, c);
        }
    }
}

/* Decodes PalmDOC's LZ77 variant. */
static int qw_mobi_palmdoc_decode(const unsigned char *data, size_t size,
                                  QwBuffer *out) {
    size_t i = 0;
    while (i < size) {
        unsigned char c = data[i++];
        if (c == 0) {
            qw_buffer_append_byte(out, '\0');
        } else if (c <= 8) {
            size_t k;
            for (k = 0; k < c && i < size; k++) {
                qw_buffer_append_byte(out, (char)data[i++]);
            }
        } else if (c <= 0x7F) {
            qw_buffer_append_byte(out, (char)c);
        } else if (c <= 0xBF) {
            unsigned char next;
            if (i >= size) {
                break;
            }
            next = data[i++];
            qw_buffer_append_byte(out, ' ');
            qw_buffer_append_byte(out, (char)(next ^ 0x80u));
        } else {
            unsigned char next;
            size_t distance;
            size_t length;
            if (i >= size) {
                break;
            }
            next = data[i++];
            distance = (size_t)((((uint32_t)c << 8) | next) & 0x3FFFu);
            length = (size_t)(((c >> 3) & 0x07u) + 3u);
            if (distance == 0 || distance > out->size) {
                continue;
            }
            {
                size_t k;
                size_t start = out->size - distance;
                for (k = 0; k < length; k++) {
                    qw_buffer_append_byte(
                        out, out->data[start + k < out->size
                                           ? start + k
                                           : out->size - 1u]);
                }
            }
        }
    }
    return QW_STATUS_OK;
}

/* --------------------------------------------------------------- blocks -- */

static int qw_mobi_add_block(QwMobi *mobi, QwBlockKind kind, QwBlock **out) {
    QwBlock *block;
    if (mobi->section == NULL) {
        return QW_STATUS_ERR_INTERNAL;
    }
    if (mobi->limits.max_blocks > 0 &&
        mobi->block_count >= mobi->limits.max_blocks) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    block = qw_flow_section_add_block(mobi->section, kind);
    if (block == NULL) {
        return QW_STATUS_ERR_OUT_OF_MEMORY;
    }
    mobi->block_count++;
    block->has_confidence = 1;
    block->confidence = 0.85;
    *out = block;
    return QW_STATUS_OK;
}

static void qw_mobi_flush(QwMobi *mobi) {
    mobi->block = NULL;
    mobi->pending = 0;
}

static void qw_mobi_start_block(QwMobi *mobi, QwBlockKind kind, int heading,
                                int list_level, int ordered) {
    qw_mobi_flush(mobi);
    mobi->pending = 1;
    mobi->pending_kind = kind;
    mobi->pending_heading = heading;
    mobi->pending_level = list_level;
    mobi->pending_ordered = ordered;
}

static void qw_mobi_ensure_block(QwMobi *mobi) {
    QwBlock *block;
    if (mobi->block != NULL) {
        return;
    }
    if (!mobi->pending) {
        mobi->pending = 1;
        mobi->pending_kind = QW_BLOCK_PARAGRAPH;
    }
    if (qw_mobi_add_block(mobi, mobi->pending_kind, &block) != QW_STATUS_OK) {
        mobi->pending = 0;
        return;
    }
    if (mobi->pending_kind == QW_BLOCK_HEADING) {
        block->heading_level = mobi->pending_heading > 0
                                   ? mobi->pending_heading
                                   : 1;
    } else if (mobi->pending_kind == QW_BLOCK_LIST) {
        block->list.level =
            (size_t)(mobi->pending_level > 0 ? mobi->pending_level : 1);
        block->list.kind = mobi->pending_ordered ? QW_LIST_ORDERED
                                                 : QW_LIST_UNORDERED;
        block->list.marker = mobi->pending_ordered ? "1." : "-";
    }
    mobi->block = block;
    mobi->pending = 0;
}

static void qw_mobi_append_space(QwBuffer *buffer) {
    if (buffer->size > 0 && buffer->data[buffer->size - 1u] == ' ') {
        return;
    }
    qw_buffer_append_byte(buffer, ' ');
}

static void qw_mobi_append_text(QwMobi *mobi, const char *text, size_t size) {
    QwBuffer buffer;
    size_t i;
    int pending_space = 0;
    if (mobi->in_style) {
        return;
    }
    qw_buffer_init(&buffer);
    if (!mobi->in_pre && size > 0 &&
        (text[0] == ' ' || text[0] == '\t' || text[0] == '\n' ||
         text[0] == '\r')) {
        qw_mobi_append_space(&buffer);
    }
    for (i = 0; i < size; i++) {
        unsigned char c = (unsigned char)text[i];
        if (!mobi->in_pre &&
            (c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
            pending_space = 1;
            continue;
        }
        if (pending_space) {
            qw_mobi_append_space(&buffer);
            pending_space = 0;
        }
        qw_buffer_append_byte(&buffer, (char)c);
    }
    if (!mobi->in_pre && pending_space) {
        qw_mobi_append_space(&buffer);
    }
    if (buffer.size == 0) {
        qw_buffer_free(&buffer);
        return;
    }
    {
        size_t k;
        int only_space = 1;
        for (k = 0; k < buffer.size; k++) {
            unsigned char c = (unsigned char)buffer.data[k];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
                only_space = 0;
                break;
            }
        }
        if (only_space) {
            qw_buffer_free(&buffer);
            return;
        }
    }
    qw_mobi_ensure_block(mobi);
    if (mobi->block != NULL) {
        QwRun *run = qw_block_add_run(mobi->block);
        if (run != NULL) {
            run->text = qw_arena_strndup(mobi->arena,
                                         (const char *)buffer.data,
                                         buffer.size);
            run->style.flags = mobi->flags |
                               (mobi->in_pre ? QW_STYLE_CODE : 0);
            run->href = mobi->href;
            run->has_confidence = 1;
            run->confidence = 0.85;
        }
    }
    qw_buffer_free(&buffer);
}

/* ------------------------------------------------------------ html scan -- */

static int qw_mobi_entity(const char *text, size_t size, size_t *consumed,
                          QwBuffer *out) {
    size_t i;
    char buffer[16];
    size_t length = 0;
    uint32_t value = 0;
    int numeric = 0;
    if (size < 3 || text[0] != '&') {
        return 0;
    }
    for (i = 1; i < size && i < 12 && text[i] != ';'; i++) {
        buffer[length++] = (char)tolower((unsigned char)text[i]);
    }
    if (i >= size || text[i] != ';') {
        return 0;
    }
    buffer[length] = '\0';
    if (buffer[0] == '#') {
        numeric = 1;
        if (length > 1 && (buffer[1] == 'x' || buffer[1] == 'X')) {
            value = (uint32_t)strtoul(buffer + 2, NULL, 16);
        } else {
            value = (uint32_t)strtoul(buffer + 1, NULL, 10);
        }
    }
    if (numeric) {
        qw_mobi_utf8_codepoint(out, value);
        *consumed = i + 1;
        return 1;
    }
    {
        static const struct {
            const char *name;
            uint32_t value;
        } entities[] = {
            {"amp", '&'},    {"lt", '<'},     {"gt", '>'},    {"quot", '"'},
            {"apos", '\''},  {"nbsp", 0xA0u}, {"mdash", 0x2014u},
            {"ndash", 0x2013u}, {"hellip", 0x2026u}, {"lsquo", 0x2018u},
            {"rsquo", 0x2019u}, {"ldquo", 0x201Cu}, {"rdquo", 0x201Du},
            {"copy", 0xA9u}, {"reg", 0xAEu},  {"trade", 0x2122u},
            {"deg", 0xB0u},  {"middot", 0xB7u}};
        size_t k;
        for (k = 0; k < sizeof(entities) / sizeof(entities[0]); k++) {
            if (strcmp(buffer, entities[k].name) == 0) {
                qw_mobi_utf8_codepoint(out, entities[k].value);
                *consumed = i + 1;
                return 1;
            }
        }
    }
    return 0;
}

static void qw_mobi_emit_figure(QwMobi *mobi, const char *attrs) {
    char recindex[32] = "";
    char alt[256] = "";
    const char *cursor = attrs;
    QwBlock *block;
    QwImage image;
    while (cursor != NULL && *cursor != '\0') {
        const char *name = cursor;
        const char *equal;
        const char *value;
        const char *end;
        while (*cursor != '\0' && *cursor != '=' && *cursor != ' ') {
            cursor++;
        }
        equal = *cursor == '=' ? cursor + 1 : NULL;
        if (equal != NULL && *equal == '"') {
            value = equal + 1;
            end = strchr(value, '"');
            if (end == NULL) {
                break;
            }
            if ((size_t)(cursor - name) == 8 &&
                strncmp(name, "recindex", 8) == 0) {
                size_t length = (size_t)(end - value);
                if (length >= sizeof(recindex)) {
                    length = sizeof(recindex) - 1u;
                }
                memcpy(recindex, value, length);
                recindex[length] = '\0';
            } else if ((size_t)(cursor - name) == 3 &&
                       strncmp(name, "alt", 3) == 0) {
                size_t length = (size_t)(end - value);
                if (length >= sizeof(alt)) {
                    length = sizeof(alt) - 1u;
                }
                memcpy(alt, value, length);
                alt[length] = '\0';
            }
            cursor = end + 1;
        } else {
            while (*cursor != '\0' && *cursor != ' ') {
                cursor++;
            }
        }
        while (*cursor == ' ') {
            cursor++;
        }
    }
    memset(&image, 0, sizeof(image));
    {
        char buffer[64];
        const char *digits = recindex;
        while (*digits == '0' && digits[1] != '\0') {
            digits++;
        }
        snprintf(buffer, sizeof(buffer), "image-%s",
                 digits[0] != '\0' ? digits : "0");
        image.name = qw_mobi_strdup(mobi, buffer);
        image.href = qw_mobi_strdup(mobi, buffer);
        image.alt = alt[0] != '\0' ? qw_mobi_strdup(mobi, alt) : NULL;
    }
    if (recindex[0] != '\0') {
        unsigned long index = strtoul(recindex, NULL, 10);
        if (index >= 1u && index <= (unsigned long)mobi->image_count) {
            const QwMobiImage *source = &mobi->images[index - 1u];
            uint8_t *copy = (uint8_t *)qw_arena_alloc(mobi->arena, source->size,
                                                      1);
            if (copy != NULL && source->size > 0u) {
                memcpy(copy, source->data, source->size);
                image.data = copy;
                image.size = source->size;
                image.media_type = source->media_type;
            }
        }
    }
    if (qw_mobi_add_block(mobi, QW_BLOCK_FIGURE, &block) != QW_STATUS_OK) {
        return;
    }
    if (qw_block_set_figure(block, &image, NULL) != QW_STATUS_OK) {
        return;
    }
    if (image.data == NULL && mobi->image_count == 0u && !mobi->warned_image) {
        mobi->warned_image = 1;
        qw_mobi_warn(mobi, "ebook/image_not_extracted",
                     "the MOBI book has no resource records for its figures",
                     NULL);
    }
}

static void qw_mobi_open_tag(QwMobi *mobi, const char *name,
                             const char *attrs, int closing) {
    if (strcmp(name, "style") == 0 || strcmp(name, "script") == 0 ||
        strcmp(name, "head") == 0) {
        mobi->in_style = !closing;
        return;
    }
    if (strcmp(name, "pre") == 0) {
        if (closing) {
            mobi->in_pre = 0;
            qw_mobi_flush(mobi);
        } else {
            qw_mobi_start_block(mobi, QW_BLOCK_CODE, 0, 0, 0);
            mobi->in_pre = 1;
        }
        return;
    }
    if (strcmp(name, "b") == 0 || strcmp(name, "strong") == 0) {
        if (closing) {
            mobi->flags &= ~QW_STYLE_BOLD;
        } else {
            mobi->flags |= QW_STYLE_BOLD;
        }
        return;
    }
    if (strcmp(name, "i") == 0 || strcmp(name, "em") == 0) {
        if (closing) {
            mobi->flags &= ~QW_STYLE_ITALIC;
        } else {
            mobi->flags |= QW_STYLE_ITALIC;
        }
        return;
    }
    if (strcmp(name, "u") == 0) {
        if (closing) {
            mobi->flags &= ~QW_STYLE_UNDERLINE;
        } else {
            mobi->flags |= QW_STYLE_UNDERLINE;
        }
        return;
    }
    if (strcmp(name, "s") == 0 || strcmp(name, "strike") == 0) {
        if (closing) {
            mobi->flags &= ~QW_STYLE_STRIKETHROUGH;
        } else {
            mobi->flags |= QW_STYLE_STRIKETHROUGH;
        }
        return;
    }
    if (strcmp(name, "code") == 0 || strcmp(name, "tt") == 0) {
        if (closing) {
            mobi->flags &= ~QW_STYLE_CODE;
        } else {
            mobi->flags |= QW_STYLE_CODE;
        }
        return;
    }
    if (strcmp(name, "a") == 0) {
        if (closing) {
            mobi->href = NULL;
        } else {
            const char *found = strstr(attrs, "href=");
            if (found != NULL) {
                const char *value = found + 5;
                if (*value == '"') {
                    const char *start = value + 1;
                    const char *end = strchr(start, '"');
                    if (end != NULL) {
                        mobi->href = qw_arena_strndup(
                            mobi->arena, start, (size_t)(end - start));
                    }
                }
            }
        }
        return;
    }
    if (closing) {
        if (strcmp(name, "p") == 0 || strcmp(name, "div") == 0 ||
            strcmp(name, "blockquote") == 0 ||
            strcmp(name, "h1") == 0 || strcmp(name, "h2") == 0 ||
            strcmp(name, "h3") == 0 || strcmp(name, "h4") == 0 ||
            strcmp(name, "h5") == 0 || strcmp(name, "h6") == 0 ||
            strcmp(name, "li") == 0) {
            qw_mobi_flush(mobi);
        } else if (strcmp(name, "ul") == 0 || strcmp(name, "ol") == 0) {
            if (mobi->list_level > 0) {
                mobi->list_level--;
            }
            mobi->ordered = 0;
        }
        return;
    }
    if (strcmp(name, "h1") == 0 || strcmp(name, "h2") == 0 ||
        strcmp(name, "h3") == 0 || strcmp(name, "h4") == 0 ||
        strcmp(name, "h5") == 0 || strcmp(name, "h6") == 0) {
        qw_mobi_start_block(mobi, QW_BLOCK_HEADING, name[1] - '0', 0, 0);
        return;
    }
    if (strcmp(name, "p") == 0) {
        qw_mobi_start_block(mobi, QW_BLOCK_PARAGRAPH, 0, 0, 0);
        return;
    }
    if (strcmp(name, "div") == 0 || strcmp(name, "body") == 0 ||
        strcmp(name, "html") == 0 || strcmp(name, "mbp:pagebreak") == 0) {
        if (strcmp(name, "mbp:pagebreak") == 0) {
            QwBlock *block;
            qw_mobi_flush(mobi);
            if (qw_mobi_add_block(mobi, QW_BLOCK_PAGE_BREAK, &block) ==
                QW_STATUS_OK) {
                (void)block;
            }
        }
        return;
    }
    if (strcmp(name, "blockquote") == 0) {
        qw_mobi_start_block(mobi, QW_BLOCK_QUOTE, 0, 0, 0);
        return;
    }
    if (strcmp(name, "ul") == 0 || strcmp(name, "ol") == 0) {
        mobi->list_level++;
        mobi->ordered = strcmp(name, "ol") == 0;
        return;
    }
    if (strcmp(name, "li") == 0) {
        qw_mobi_start_block(mobi, QW_BLOCK_LIST, 0,
                            mobi->list_level > 0 ? mobi->list_level : 1,
                            mobi->ordered);
        return;
    }
    if (strcmp(name, "br") == 0) {
        if (mobi->block == NULL) {
            qw_mobi_ensure_block(mobi);
        }
        if (mobi->block != NULL) {
            QwRun *run = qw_block_add_run(mobi->block);
            if (run != NULL) {
                run->text = qw_mobi_strdup(mobi, "\n");
            }
        }
        return;
    }
    if (strcmp(name, "img") == 0) {
        qw_mobi_emit_figure(mobi, attrs);
        return;
    }
    if (strcmp(name, "hr") == 0) {
        QwBlock *block;
        qw_mobi_flush(mobi);
        if (qw_mobi_add_block(mobi, QW_BLOCK_HR, &block) != QW_STATUS_OK) {
            return;
        }
        (void)block;
        return;
    }
    if (strcmp(name, "table") == 0 || strcmp(name, "tr") == 0 ||
        strcmp(name, "td") == 0 || strcmp(name, "th") == 0) {
        /* Simple tables degrade to tab-separated paragraph rows. */
        if (strcmp(name, "tr") == 0) {
            qw_mobi_start_block(mobi, QW_BLOCK_PARAGRAPH, 0, 0, 0);
        } else if ((strcmp(name, "td") == 0 || strcmp(name, "th") == 0) &&
                   mobi->block != NULL && mobi->block->run_count > 0) {
            QwRun *run = qw_block_add_run(mobi->block);
            if (run != NULL) {
                run->text = qw_mobi_strdup(mobi, "\t");
            }
        }
        return;
    }
}

static void qw_mobi_scan_html(QwMobi *mobi, const char *html, size_t size) {
    size_t i = 0;
    QwBuffer text;
    qw_buffer_init(&text);
    while (i < size) {
        if (html[i] == '<') {
            size_t end;
            if (i + 3 < size && html[i + 1] == '!' && html[i + 2] == '-' &&
                html[i + 3] == '-') {
                size_t close = i + 4;
                while (close + 2 < size &&
                       !(html[close] == '-' && html[close + 1] == '-' &&
                         html[close + 2] == '>')) {
                    close++;
                }
                i = close + 3 <= size ? close + 3 : size;
                continue;
            }
            end = i + 1;
            while (end < size && html[end] != '>') {
                end++;
            }
            {
                size_t start = i + 1;
                size_t stop = end;
                int closing = 0;
                char name[64];
                size_t length;
                while (start < stop &&
                       (html[start] == '/' || isspace((unsigned char)html[start]))) {
                    if (html[start] == '/') {
                        closing = 1;
                    }
                    start++;
                }
                length = 0;
                while (start + length < stop && length + 1u < sizeof(name) &&
                       (isalnum((unsigned char)html[start + length]) ||
                        html[start + length] == ':' ||
                        html[start + length] == '-')) {
                    name[length] = (char)tolower((unsigned char)html[start + length]);
                    length++;
                }
                name[length] = '\0';
                if (length > 0) {
                    const char *attrs = start + length < stop
                                            ? html + start + length
                                            : "";
                    qw_mobi_open_tag(mobi, name, attrs, closing);
                }
            }
            i = end < size ? end + 1 : size;
            continue;
        }
        {
            size_t start = i;
            size_t consumed;
            QwBuffer decoded;
            qw_buffer_init(&decoded);
            while (i < size && html[i] != '<') {
                if (html[i] == '&' &&
                    qw_mobi_entity(html + i, size - i, &consumed, &decoded)) {
                    i += consumed;
                } else {
                    qw_buffer_append_byte(&decoded, html[i]);
                    i++;
                }
            }
            if (i > start) {
                qw_mobi_append_text(mobi, (const char *)decoded.data,
                                    decoded.size);
            }
            qw_buffer_free(&decoded);
        }
    }
    qw_buffer_free(&text);
    qw_mobi_flush(mobi);
}

/* ------------------------------------------------------------- metadata -- */

static void qw_mobi_exth(QwMobi *mobi, const unsigned char *record,
                         size_t record_size, uint32_t mobi_length,
                         QwMetadata *metadata) {
    size_t offset = 16u + (size_t)mobi_length;
    uint32_t count;
    uint32_t i;
    size_t length;
    if (record_size < offset + 12u ||
        memcmp(record + offset, "EXTH", 4) != 0) {
        return;
    }
    length = qw_mobi_be32(record + offset + 4);
    count = qw_mobi_be32(record + offset + 8);
    offset += 12u;
    if (length > record_size || offset > record_size) {
        return;
    }
    for (i = 0; i < count && offset + 8u <= record_size; i++) {
        uint32_t type = qw_mobi_be32(record + offset);
        uint32_t record_length = qw_mobi_be32(record + offset + 4);
        const char *value = (const char *)(record + offset + 8u);
        size_t value_length;
        if (record_length < 8u || offset + record_length > record_size) {
            break;
        }
        value_length = (size_t)record_length - 8u;
        {
            QwBuffer buffer;
            const char *text;
            qw_buffer_init(&buffer);
            qw_buffer_append(&buffer, value, value_length);
            qw_buffer_terminate(&buffer);
            text = qw_arena_strdup(mobi->arena, (const char *)buffer.data);
            if (type == 100u && metadata->author == NULL) {
                metadata->author = text;
            } else if (type == 503u && metadata->title == NULL) {
                metadata->title = text;
            } else if (type == 504u && metadata->subject == NULL) {
                metadata->subject = text;
            } else if (type == 105u && metadata->subject == NULL) {
                metadata->subject = text;
            } else if (type == 106u && metadata->created == NULL) {
                metadata->created = text;
            } else if (type == 101u && metadata->producer == NULL) {
                metadata->producer = text;
            } else if (type == 108u && metadata->creator == NULL) {
                metadata->creator = text;
            } else if (type == 524u) {
                uint32_t code = value_length >= 4u
                                    ? qw_mobi_be32((const unsigned char *)value)
                                    : 1033u;
                const char *language = "en";
                switch (code) {
                case 1036u: language = "fr"; break;
                case 1031u: language = "de"; break;
                case 1034u: language = "es"; break;
                case 1040u: language = "it"; break;
                case 1041u: language = "ja"; break;
                case 2052u: language = "zh"; break;
                case 1049u: language = "ru"; break;
                default: language = "en"; break;
                }
                metadata->language = qw_mobi_strdup(mobi, language);
            }
            qw_buffer_free(&buffer);
        }
        offset += record_length;
    }
}

/* ---------------------------------------------------------------- read --- */

typedef struct QwMobiRecord {
    const unsigned char *data;
    size_t size;
} QwMobiRecord;

/* ---------------------------------------------------------------- repair --- */

static const unsigned char *qw_mobi_find(const unsigned char *data, size_t size,
                                         const char *needle) {
    size_t needle_length = strlen(needle);
    size_t i;
    if (needle_length == 0 || size < needle_length) {
        return NULL;
    }
    for (i = 0; i + needle_length <= size; i++) {
        if (memcmp(data + i, needle, needle_length) == 0) {
            return data + i;
        }
    }
    return NULL;
}

/* Rebuilds the record table around a PalmDOC/MOBI header found by scanning. */
static int qw_mobi_recover_records(const unsigned char *data, size_t size,
                                   QwMobiRecord **out, uint16_t *out_count) {
    const unsigned char *magic = qw_mobi_find(data, size, "MOBI");
    size_t record0;
    uint16_t compression;
    uint16_t text_records;
    uint32_t text_length;
    uint32_t mobi_length;
    uint32_t full_name_offset;
    uint32_t full_name_length;
    uint32_t exth_flags;
    size_t record0_size;
    size_t text_start;
    QwMobiRecord *records;
    size_t i;
    if (magic == NULL || (size_t)(magic - data) < 16u) {
        return 0;
    }
    record0 = (size_t)(magic - data) - 16u;
    if (record0 + 132u > size) {
        return 0;
    }
    compression = qw_mobi_be16(data + record0);
    text_length = qw_mobi_be32(data + record0 + 4);
    text_records = qw_mobi_be16(data + record0 + 8);
    if ((compression != QW_MOBI_COMPRESSION_NONE &&
         compression != QW_MOBI_COMPRESSION_PALMDOC) ||
        text_records == 0 || text_length == 0) {
        return 0;
    }
    mobi_length = qw_mobi_be32(data + record0 + 20);
    full_name_offset = qw_mobi_be32(data + record0 + 84);
    full_name_length = qw_mobi_be32(data + record0 + 88);
    exth_flags = qw_mobi_be32(data + record0 + 128);
    record0_size = 16u + mobi_length;
    if (record0_size < 16u + 232u) {
        record0_size = 16u + 232u;
    }
    if (full_name_offset > 0 && full_name_length > 0 &&
        (size_t)full_name_offset + full_name_length > record0_size) {
        record0_size = (size_t)full_name_offset + full_name_length;
    }
    if ((exth_flags & 0x40u) != 0 && mobi_length > 0) {
        size_t exth = 16u + (size_t)mobi_length;
        if (exth + 12u <= size && memcmp(data + record0 + exth, "EXTH", 4) == 0) {
            uint32_t exth_length = qw_mobi_be32(data + record0 + exth + 4);
            if ((size_t)exth_length + exth > record0_size) {
                record0_size = exth + exth_length;
            }
        }
    }
    text_start = record0 + record0_size;
    if (text_start >= size) {
        return 0;
    }
    records = (QwMobiRecord *)calloc((size_t)text_records + 1u,
                                     sizeof(QwMobiRecord));
    if (records == NULL) {
        return 0;
    }
    records[0].data = data + record0;
    records[0].size = record0_size;
    for (i = 0; i < text_records; i++) {
        size_t offset = text_start + i * 4096u;
        size_t length;
        if (offset >= size) {
            free(records);
            return 0;
        }
        length = size - offset;
        if (length > 4096u) {
            length = 4096u;
        }
        records[i + 1u].data = data + offset;
        records[i + 1u].size = length;
    }
    *out = records;
    *out_count = (uint16_t)(text_records + 1u);
    return 1;
}

/* R2: salvage an HTML fragment from raw bytes when the container is gone. */
static int qw_mobi_salvage_html(QwMobi *mobi, const unsigned char *data,
                                size_t size, QwDocumentBuilder *builder) {
    const unsigned char *html = qw_mobi_find(data, size, "<html");
    QwBuffer decoded;
    if (html == NULL) {
        html = qw_mobi_find(data, size, "<body");
    }
    if (html == NULL) {
        return 0;
    }
    mobi->section = qw_builder_add_flow_section(builder);
    if (mobi->section == NULL) {
        return 0;
    }
    qw_buffer_init(&decoded);
    qw_buffer_append(&decoded, html, size - (size_t)(html - data));
    if (qw_buffer_terminate(&decoded) != QW_STATUS_OK) {
        qw_buffer_free(&decoded);
        return 0;
    }
    qw_mobi_scan_html(mobi, (const char *)decoded.data, decoded.size);
    qw_buffer_free(&decoded);
    if (mobi->block_count == 0) {
        return 0;
    }
    qw_document_builder_set_provenance_confidence(builder, 0.5, 1);
    qw_mobi_warn(mobi, "ebook/salvage_text",
                 "salvaged HTML text from the raw MOBI bytes", NULL);
    if (mobi->report != NULL) {
        qw_report_add_repair_action(mobi->report, QW_REPAIR_R2,
                                    QW_DAMAGE_CONTENT, "ebook/salvage_text",
                                    "salvaged HTML text from the raw MOBI bytes",
                                    0.5, 1);
    }
    return 1;
}

static const char *qw_mobi_image_media(const unsigned char *data, size_t size) {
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

/* Collects resource records starting at the MOBI first-image index. Records
 * usually carry a 12-byte resource header before the encoded image. */
static void qw_mobi_extract_images(QwMobi *mobi, QwMobiRecord *records,
                                   uint16_t num_records,
                                   uint32_t first_image_index) {
    size_t capacity;
    size_t count = 0u;
    size_t index;

    if (first_image_index == 0u || first_image_index == 0xFFFFFFFFu ||
        first_image_index >= (uint32_t)num_records) {
        return;
    }
    capacity = (size_t)num_records - first_image_index;
    mobi->images = (QwMobiImage *)qw_arena_alloc(
        mobi->arena, capacity * sizeof(QwMobiImage), 8);
    if (mobi->images == NULL) {
        return;
    }
    for (index = first_image_index; index < (size_t)num_records; index++) {
        const unsigned char *data = records[index].data;
        size_t size = records[index].size;
        size_t skip = 0u;
        const char *media = qw_mobi_image_media(data, size);
        if (media == NULL && size > 12u) {
            media = qw_mobi_image_media(data + 12u, size - 12u);
            if (media != NULL) {
                skip = 12u;
            }
        }
        if (media == NULL) {
            continue;
        }
        mobi->images[count].data = data + skip;
        mobi->images[count].size = size - skip;
        mobi->images[count].media_type = media;
        count++;
        if (count >= capacity) {
            break;
        }
    }
    mobi->image_count = count;
}

static int qw_mobi_read(const QwProvider *provider, QwSource *source,
                        const QwReadOptions *options,
                        QwDocumentBuilder *builder, QwReport *report) {
    QwMobi mobi;
    QwLimits limits;
    QwBuffer buffer;
    QwError error;
    uint16_t num_records;
    QwMobiRecord *records = NULL;
    uint16_t compression;
    uint32_t text_length;
    uint16_t text_records;
    uint16_t encryption;
    uint32_t text_encoding = 65001u;
    uint32_t mobi_length = 0;
    uint32_t full_name_offset = 0;
    uint32_t full_name_length = 0;
    uint32_t exth_flags = 0;
    QwBuffer text;
    int status;
    size_t i;
    uint32_t file_version = 0;
    int repair_level = QW_REPAIR_NONE;
    int recovered = 0;

    (void)provider;
    memset(&mobi, 0, sizeof(mobi));
    mobi.arena = qw_document_builder_arena(builder);
    mobi.builder = builder;
    mobi.report = report;
    qw_limits_init(&limits);
    if (options != NULL) {
        limits = options->limits;
        repair_level = options->repair_level;
    }
    qw_limits_apply_defaults(&limits);
    mobi.limits = limits;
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
    if (buffer.size < 78 || memcmp(buffer.data + 60, "BOOK", 4) != 0 ||
        memcmp(buffer.data + 64, "MOBI", 4) != 0) {
        if (repair_level >= QW_REPAIR_R1 &&
            qw_mobi_recover_records(buffer.data, buffer.size, &records,
                                    &num_records)) {
            recovered = 1;
        } else if (repair_level >= QW_REPAIR_R2 &&
                   qw_mobi_salvage_html(&mobi, buffer.data, buffer.size,
                                        builder)) {
            qw_buffer_free(&buffer);
            return QW_STATUS_OK;
        } else {
            qw_buffer_free(&buffer);
            return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                     "ebook/not_mobi",
                                     "the file is not a PalmDB/MOBI container",
                                     NULL);
        }
    } else {
        num_records = qw_mobi_be16(buffer.data + 76);
        if (num_records == 0 ||
            buffer.size < 78u + (size_t)num_records * 8u) {
            if (repair_level >= QW_REPAIR_R2 &&
                qw_mobi_salvage_html(&mobi, buffer.data, buffer.size,
                                     builder)) {
                qw_buffer_free(&buffer);
                return QW_STATUS_OK;
            }
            qw_buffer_free(&buffer);
            return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                     "ebook/mobi_malformed",
                                     "the record table is truncated", NULL);
        }
        records = (QwMobiRecord *)calloc(num_records, sizeof(QwMobiRecord));
        if (records == NULL) {
            qw_buffer_free(&buffer);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        for (i = 0; i < num_records; i++) {
            uint32_t offset = qw_mobi_be32(buffer.data + 78 + i * 8u);
            uint32_t next = i + 1u < num_records
                                ? qw_mobi_be32(buffer.data + 78 + (i + 1u) * 8u)
                                : (uint32_t)buffer.size;
            if (offset >= buffer.size || next > buffer.size || next <= offset) {
                free(records);
                if (repair_level >= QW_REPAIR_R2 &&
                    qw_mobi_salvage_html(&mobi, buffer.data, buffer.size,
                                         builder)) {
                    qw_buffer_free(&buffer);
                    return QW_STATUS_OK;
                }
                qw_buffer_free(&buffer);
                return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                         "ebook/mobi_malformed",
                                         "a record offset is out of bounds",
                                         NULL);
            }
            records[i].data = buffer.data + offset;
            records[i].size = (size_t)(next - offset);
        }
    }
    if (recovered) {
        qw_mobi_warn(&mobi, "ebook/rebuild_record_table",
                     "rebuilt the PalmDB record table around the MOBI header",
                     NULL);
        if (mobi.report != NULL) {
            qw_report_add_repair_action(
                mobi.report, QW_REPAIR_R1, QW_DAMAGE_STRUCTURE,
                "ebook/rebuild_record_table",
                "rebuilt the PalmDB record table around the MOBI header", 0.7,
                1);
        }
    }
    if (records[0].size < 16u) {
        free(records);
        qw_buffer_free(&buffer);
        return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                 "ebook/mobi_malformed",
                                 "the PalmDOC header is truncated", NULL);
    }
    compression = qw_mobi_be16(records[0].data);
    text_length = qw_mobi_be32(records[0].data + 4);
    text_records = qw_mobi_be16(records[0].data + 8);
    encryption = qw_mobi_be16(records[0].data + 12);
    if (encryption != 0) {
        free(records);
        qw_buffer_free(&buffer);
        return qw_mobi_set_error(&mobi, QW_STATUS_ERR_SECURITY,
                                 "ebook/drm_protected",
                                 "the MOBI book is DRM encrypted", NULL);
    }
    if (compression == QW_MOBI_COMPRESSION_HUFFCDIC) {
        free(records);
        qw_buffer_free(&buffer);
        return qw_mobi_set_error(&mobi, QW_STATUS_ERR_UNSUPPORTED,
                                 "ebook/huffcdic_unsupported",
                                 "HuffCdic compressed MOBI books are not supported yet",
                                 NULL);
    }
    if (compression != QW_MOBI_COMPRESSION_NONE &&
        compression != QW_MOBI_COMPRESSION_PALMDOC) {
        free(records);
        qw_buffer_free(&buffer);
        return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                 "ebook/mobi_unsupported_compression",
                                 "unknown MOBI text compression", NULL);
    }
    if (records[0].size >= 16u + 8u &&
        memcmp(records[0].data + 16, "MOBI", 4) == 0) {
        mobi_length = qw_mobi_be32(records[0].data + 20);
        text_encoding = qw_mobi_be32(records[0].data + 28);
        file_version = qw_mobi_be32(records[0].data + 36);
        if (records[0].size >= 88u) {
            full_name_offset = qw_mobi_be32(records[0].data + 84);
            full_name_length = qw_mobi_be32(records[0].data + 88);
        }
        if (records[0].size >= 132u) {
            exth_flags = qw_mobi_be32(records[0].data + 128);
        }
        if (records[0].size >= 16u + 0x60u) {
            uint32_t first_image_index =
                qw_mobi_be32(records[0].data + 16u + 0x5Cu);
            qw_mobi_extract_images(&mobi, records, num_records,
                                   first_image_index);
        }
    }
    if (text_records == 0 || text_records + 1u > num_records) {
        free(records);
        qw_buffer_free(&buffer);
        return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                 "ebook/mobi_no_text",
                                 "the MOBI book has no text records", NULL);
    }
    /* A KF8/AZW3 hybrid carries a BOUNDARY marker. The marker is a separate
     * record in real files; scanning the whole container also catches files
     * whose record table was rebuilt or truncated. */
    if (file_version >= 8u &&
        qw_mobi_find(buffer.data, buffer.size, "BOUNDARY") != NULL) {
        free(records);
        qw_buffer_free(&buffer);
        return qw_mobi_set_error(
            &mobi, QW_STATUS_ERR_UNSUPPORTED, "ebook/kf8_unsupported",
            "KF8/AZW3 hybrid books are not supported yet", NULL);
    }
    qw_buffer_init(&text);
    for (i = 0; i < text_records; i++) {
        const QwMobiRecord *record = &records[i + 1u];
        if (compression == QW_MOBI_COMPRESSION_NONE) {
            qw_buffer_append(&text, record->data, record->size);
        } else {
            if (qw_mobi_palmdoc_decode(record->data, record->size, &text) !=
                QW_STATUS_OK) {
                break;
            }
        }
    }
    if (text_length > 0 && text.size > text_length) {
        text.size = text_length;
        qw_buffer_terminate(&text);
    }
    if (text.size == 0) {
        qw_buffer_free(&text);
        free(records);
        qw_buffer_free(&buffer);
        return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                 "ebook/mobi_no_text",
                                 "the MOBI book has no decodable text", NULL);
    }
    {
        QwBuffer utf8;
        qw_buffer_init(&utf8);
        if (text_encoding == 65001u) {
            qw_buffer_append(&utf8, text.data, text.size);
        } else if (text_encoding == 1252u) {
            qw_mobi_decode_cp1252(&utf8, text.data, text.size);
        } else {
            qw_mobi_decode_cp1252(&utf8, text.data, text.size);
            qw_mobi_warn(&mobi, "ebook/mobi_encoding",
                         "unknown text encoding; bytes were decoded as Windows-1252",
                         NULL);
        }
        if (qw_buffer_terminate(&utf8) != QW_STATUS_OK) {
            qw_buffer_free(&utf8);
            qw_buffer_free(&text);
            free(records);
            qw_buffer_free(&buffer);
            return QW_STATUS_ERR_OUT_OF_MEMORY;
        }
        /* The section is created below; the text is scanned once. */
        qw_buffer_free(&utf8);
    }
    {
        QwMetadata *metadata = qw_document_builder_metadata(builder);
        if (metadata != NULL) {
            if (exth_flags != 0 && mobi_length > 0) {
                qw_mobi_exth(&mobi, records[0].data, records[0].size,
                             mobi_length, metadata);
            }
            if (metadata->title == NULL && full_name_offset > 0 &&
                full_name_length > 0 &&
                (size_t)full_name_offset + full_name_length <=
                    records[0].size) {
                metadata->title = qw_arena_strndup(
                    mobi.arena,
                    (const char *)records[0].data + full_name_offset,
                    full_name_length);
            }
            if (metadata->language == NULL) {
                metadata->language = qw_mobi_strdup(&mobi, "en");
            }
        }
    }
    qw_document_builder_set_provenance_confidence(builder, 0.85, 1);
    mobi.section = qw_builder_add_flow_section(builder);
    if (mobi.section == NULL) {
        qw_buffer_free(&text);
        free(records);
        qw_buffer_free(&buffer);
        return QW_STATUS_ERR_INTERNAL;
    }
    /* Re-scan with a section: the first scan ran before the section existed. */
    mobi.block_count = 0;
    {
        QwBuffer utf8;
        qw_buffer_init(&utf8);
        if (text_encoding == 65001u) {
            qw_buffer_append(&utf8, text.data, text.size);
        } else {
            qw_mobi_decode_cp1252(&utf8, text.data, text.size);
        }
        qw_buffer_terminate(&utf8);
        qw_mobi_scan_html(&mobi, (const char *)utf8.data, utf8.size);
        qw_buffer_free(&utf8);
    }
    qw_buffer_free(&text);
    free(records);
    qw_buffer_free(&buffer);
    if (mobi.block_count == 0) {
        return qw_mobi_set_error(&mobi, QW_STATUS_ERR_FORMAT,
                                 "ebook/mobi_no_text",
                                 "the MOBI text produced no readable blocks",
                                 NULL);
    }
    (void)file_version;
    return QW_STATUS_OK;
}

/* ------------------------------------------------------------ provider --- */

static const char *const qw_mobi_formats[] = {"mobi", "azw3"};
static const QwExtension qw_mobi_extensions[] = {
    {".mobi", "mobi"}, {".azw", "azw3"}, {".azw3", "azw3"}};
static const char *const qw_mobi_oracles[] = {"kindleunpack", "calibre"};
static const char *const qw_mobi_targets[] = {"mobi"};
static const char *const qw_azw3_targets[] = {"azw3"};

static const QwProvider qw_mobi_provider_descriptor = {
    "mobi",
    "1",
    qw_mobi_formats,
    2,
    qw_mobi_extensions,
    3,
    {QW_VIEW_MASK(QW_VIEW_FLOW), QW_TIER_T1, QW_QUALITY_B,
     QW_REPAIR_MASK_R1 | QW_REPAIR_MASK_R2, qw_mobi_read},
    {qw_mobi_targets, 1, QW_VIEW_MASK(QW_VIEW_FLOW),
     QW_VIEW_MASK(QW_VIEW_FLOW),
     QW_FEATURE_TEXT | QW_FEATURE_STYLE | QW_FEATURE_TABLE | QW_FEATURE_LINK |
         QW_FEATURE_IMAGE | QW_FEATURE_METADATA,
     QW_TIER_T1, QW_QUALITY_B, qw_mobi_write},
    {0, 0, 0, 0, 0, 0, 0},
    {"corpus/quirewise-ebook/mobi@1.0", qw_mobi_oracles, 2, "reports/quirewise-ebook/mobi.json"},
    NULL,
    0};

/* AZW3 shares the MOBI reader and descriptor shape but has its own id. */
static const QwProvider qw_azw3_provider_descriptor = {
    "azw3",
    "1",
    qw_mobi_formats,
    2,
    qw_mobi_extensions,
    3,
    {QW_VIEW_MASK(QW_VIEW_FLOW), QW_TIER_T1, QW_QUALITY_B,
     QW_REPAIR_MASK_R1 | QW_REPAIR_MASK_R2, qw_mobi_read},
    {qw_azw3_targets, 1, QW_VIEW_MASK(QW_VIEW_FLOW),
     QW_VIEW_MASK(QW_VIEW_FLOW),
     QW_FEATURE_TEXT | QW_FEATURE_STYLE | QW_FEATURE_TABLE | QW_FEATURE_LINK |
         QW_FEATURE_IMAGE | QW_FEATURE_METADATA,
     QW_TIER_T1, QW_QUALITY_B, qw_mobi_write},
    {0, 0, 0, 0, 0, 0, 0},
    {"corpus/quirewise-ebook/mobi@1.0", qw_mobi_oracles, 2, "reports/quirewise-ebook/mobi.json"},
    NULL,
    0};

const QwProvider *quirewise_mobi_provider(void) {
    return &qw_mobi_provider_descriptor;
}

const QwProvider *quirewise_azw3_provider(void) {
    return &qw_azw3_provider_descriptor;
}
