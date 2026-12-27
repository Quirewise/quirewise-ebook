# Quirewise::Ebook usage

`quirewise_ebook_register_all(&error)` registers every ebook reader. The
providers follow the same contract as the rest of the format packages: a static
`QwProvider` describes the formats, extensions, views, tier, quality, repair
capabilities and conformance reference, and `qw_read`/`qw_convert` dispatch by
content detection first.

## EPUB

```c
#include "quirewise/core/core.h"
#include "quirewise/ebook/ebook.h"

QwError error;
qw_error_clear(&error);
quirewise_ebook_register_all(&error);

QwReadOptions options;
qw_read_options_init(&options);
options.format_hint = "epub";

QwSource source;
qw_source_file("book.epub", &source, &error);
QwDocument *document = NULL;
int status = qw_read(&source, &options, &document, NULL);
qw_source_close(&source);
```

The document has the Flow view: for every spine item (in reading order) the
XHTML body is mapped to headings, paragraphs, lists, tables, code, figures,
quotes and rules. The chapter path sets the base for relative `img`/`a` hrefs,
so `img src="images/pic.png"` in `OEBPS/ch1.xhtml` becomes
`OEBPS/images/pic.png`.

### Footnote links

The EPUB reader recognizes an XHTML `aside` with an EPUB `footnote` type,
a `doc-footnote` role, or the legacy `footnote` class. The Flow view stores
its text and inline styles in a `QW_BLOCK_FOOTNOTE`. Nested blocks become
inline content. The original nested structure is not retained.

Paragraph, heading and list links to a unique note use `#` followed by the Flow
block ID. For example, a link to `../notes.xhtml#n1` can become
`#flow:block:3`. Compare the part after `#` with the destination block's
`id` in the same document. IDs can change when a book is rebuilt. The EPUB
writer emits the block ID on the note in its single output chapter.

The lookup uses the chapter path and fragment together. Duplicate note IDs
within one chapter produce `ebook/ambiguous_footnote`. An explicit local
`noteref` without a matching note produces `ebook/missing_footnote`.
Neither case rewrites the link to an arbitrary block. Ordinary unresolved
links retain the usual link handling. This mapping covers linear spine
chapters and does not reconstruct the original navigation document.

Nested lists retain their level and ordered or unordered kind. Inline links
and emphasis on a list item are read before its child lists. Whitespace-only
indentation around a nested list is excluded from the parent item's text.
The Flow view groups the parent's inline content before its children.

Metadata: `dc:title → title`, `dc:creator → author`, `dc:language → language`,
`dc:subject → subject`, `dc:description → subject` when no subject is present.

### Errors

| Code | Status | Meaning |
|---|---|---|
| `ebook/not_epub` | FORMAT | not a ZIP/EPUB package, foreign mimetype, or no container rootfile |
| `ebook/opf_malformed` | FORMAT | OPF cannot be parsed or has no spine |
| `ebook/epub_no_chapters` | FORMAT | no spine chapter produced content |

### Warnings

| Code | Meaning |
|---|---|
| `ebook/container_missing` | R1 scanned for the OPF because `META-INF/container.xml` was missing |
| `ebook/chapter_missing` / `ebook/chapter_malformed` | a spine item is missing or unparsable; the rest is kept |
| `ebook/image_not_extracted` | image bytes are not embedded yet |
| `ebook/image_in_text` | an inline image inside a run was dropped |

## FB2

FB2 is a single XML document. The reader maps `description/title-info` to
metadata, then walks `body/section` recursively: `title` becomes a heading
(level by section nesting), `p`/`v` paragraphs, `epigraph`/`cite` containers,
`poem/stanza` verses, `table`, and `image` figures whose `xlink:href="#id"`
resolves to a `binary` element's `content-type`.

Errors: `ebook/not_fb2` (root is not `FictionBook`), `ebook/fb2_no_content`
(no readable blocks). Repair: none.

## MOBI / AZW3

The reader accepts PalmDB containers with type `BOOK`/creator `MOBI`:

1. PalmDOC header (compression, text length/records, encryption);
2. MOBI header (encoding, file version, EXTH pointer);
3. text records decoded as UTF-8 or Windows-1252, decompressed with the
   PalmDOC LZ77 variant when needed;
4. HTML fragments mapped to Flow blocks (headings, paragraphs, lists, quotes,
   `pre`, figures, page breaks, inline styling and links);
5. EXTH metadata (author/title/subject/language).

Errors: `ebook/not_mobi`, `ebook/mobi_malformed`, `ebook/mobi_no_text`,
`ebook/drm_protected` (SECURITY), `ebook/huffcdic_unsupported` (UNSUPPORTED).
Repair: none.

## Writing

```c
QwWriteOptions options;
qw_write_options_init(&options);
QwSink sink;
qw_sink_file("out.epub", 0, &sink, &error);
status = qw_write(document, "epub", &options, &sink, report);
qw_sink_close(&sink);
```

Use `"mobi"` or `"azw3"` for the PalmDB writers. All three writers accept the
Flow view only and return `QW_STATUS_ERR_UNSUPPORTED` otherwise. EPUB embeds
image bytes when present; MOBI/AZW3 write the alt text and warn
(`ebook/image_not_embedded`).

## Conformance

The provider declares the `corpus/quirewise-ebook/epub@1.0` reference and the synthetic
fixtures used by `quirewise-conformance`. EPUB, FB2, MOBI and AZW3 are implemented readers in
this package.
