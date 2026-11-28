# Quirewise::Ebook

Ebook providers for the v0.4 provider contract. EPUB, MOBI and AZW3 write the
same-named target; FB2 is read-only. All formats map to the Flow view and
support R1/R2 repair; EPUB also declares R3.

| Format | ID | Extensions | Views | Tier | Quality | Repair | Write |
|---|---|---|---|---|---|---|---|
| EPUB 2/3 | `epub` | `.epub` | Flow | T1 | A | R1, R2, R3 | `epub` |
| FB2 | `fb2` | `.fb2` | Flow | T1 | A | R1, R2 | — |
| MOBI | `mobi` | `.mobi` | Flow | T1 | B | R1, R2 | `mobi` |
| AZW3 | `azw3` | `.azw`, `.azw3` | Flow | T1 | B | R1, R2 | `azw3` |

The package uses the core ZIP reader (`quirewise/core/zip.h`) and strict XML DOM
(`quirewise/core/xml.h`); no third-party runtime dependencies.

## Supported constructs

| Area | Coverage |
|---|---|
| Container | `mimetype` validation (`application/epub+zip`), `META-INF/container.xml` → OPF rootfile |
| OPF | package metadata (`dc:title/creator/language/subject/description`), manifest items, spine order (`linear="no"` skipped) |
| Chapters | spine-ordered XHTML/HTML; relative href resolution with `..` normalisation |
| Blocks | headings h1–h6, paragraphs, div/section/article/header/footer/main/aside/nav transparency, lists (nested, ordered/unordered), tables with header detection, `pre/code` with language class, block quotes, figures with captions, `hr`, page bodies |
| Inline | bold/italic/underline/strike, code, sub/sup, links (`href`), `<br>`, whitespace collapsing |
| Images | EPUB figure `img src` resolved to a package path **and the bytes are copied into `QwImage.data`** when the package member is readable; MOBI/AZW3 resource records from the MOBI first-image index are decoded as JPEG/PNG/GIF/BMP (a 12-byte resource header is skipped) and mapped to `<img recindex="N">` figures. A missing member/image reports `ebook/image_not_extracted` once |
| FB2 | `description` metadata (book-title/author/lang/annotation/date), recursive sections → heading levels, paragraphs, epigraph/cite/poem/stanza verses, tables, UTF-8/Windows-1251/UTF-16 input (BOM or XML declaration, transcoded to UTF-8), `<binary>` base64 decoded into `QwImage.data`, notes body → footnote blocks, footnote-style links |
| MOBI/AZW3 | PalmDB header, PalmDOC/PalmDOC-LZ77 text (plain and compressed), UTF-8 and Windows-1252 decoding (the latter converted to UTF-8), EXTH metadata (author/title/subject/language/created/publisher/contributor), HTML fragments → headings/paragraphs/lists/quotes/code/figures/page breaks, inline styles/links, `recindex` image references |
| Metadata | title, author, language, subject, description fallback |
| Repair | EPUB: R1 recovers a missing container by scanning for an `.opf`; R2 keeps readable chapters and warns about unparsable ones; R3 rebuilds the spine from chapter parts when the OPF is missing |
| Errors | `ebook/not_epub`, `ebook/opf_malformed`, `ebook/epub_no_chapters`, `ebook/not_fb2`, `ebook/fb2_malformed`, `ebook/fb2_no_content`, `ebook/fb2_encoding`, `ebook/not_mobi`, `ebook/mobi_malformed`, `ebook/mobi_no_text`, `ebook/drm_protected` (SECURITY), `ebook/huffcdic_unsupported` (UNSUPPORTED), `ebook/kf8_unsupported` (UNSUPPORTED) |

## Writers

| Target | ID | Views | Tier | Quality | Preserves |
|---|---|---|---|---|---|
| EPUB 3 | `epub` | Flow | T1 | A | text, style, table, image, link, metadata |
| MOBI | `mobi` | Flow | T1 | B | text, style, table, link, metadata |
| AZW3 | `azw3` | Flow | T1 | B | text, style, table, link, metadata |

- **EPUB**: deterministic package with `mimetype`, `META-INF/container.xml`, OPF
  metadata/manifest/spine, one XHTML chapter, a nav document generated from the
  flow headings (anchor + heading text), `cover.xhtml` plus `<meta
  name="cover">` and `properties="cover-image"` when an embedded image exists,
  CSS and embedded images when the IR carries bytes. `dcterms:modified` is a
  fixed value; two writes are byte-identical. A figure without bytes reports
  `ebook/image_not_embedded`.
- **MOBI/AZW3**: deterministic PalmDB container with a PalmDOC header (stored
  text), MOBI header version 6 (`mobi`) or 8 (`azw3`), EXTH metadata (title,
  author, subject, language, created, publisher, contributor, cover/thumb
  offsets), a Mobi7 contents page with `<a filepos>` links plus a `<guide>`
  reference, and an HTML fragment mapped from the Flow view. Figure images are
  embedded as resource records (12-byte record header + JPEG/PNG/GIF/BMP); the
  MOBI `first image index` field points at them and EXTH 201/202/203 mark the
  first image as the cover. A figure without bytes falls back to alt text and
  reports `ebook/image_not_embedded`. AZW3 currently writes a Mobi7-style payload
  in a version-8 header; it does not generate a KF8 skeleton/fragment/NCX index.

## Known limitations

- MOBI/AZW3: the first embedded image doubles as the cover; the IR has no
  separate cover field yet. Resource records other than images (fonts, audio,
  video) are not extracted.
- HuffCdic-compressed MOBI books are not supported
  (`ebook/huffcdic_unsupported`).
- KF8/AZW3: skeleton, fragment, FDST and NCX overlays are not interpreted on
  read and not generated on write; `azw3` is a Mobi7 payload in a v8 header.
  The Mobi7 contents page + `<guide>` are written for both `mobi` and `azw3`,
  but a real KF8 NCX is not. A v8 container carrying the `BOUNDARY` marker is
  rejected with `ebook/kf8_unsupported` instead of being misread as Mobi7.
- FB2: Windows-1251 and UTF-16 are transcoded to UTF-8; other legacy encodings
  are rejected with `ebook/fb2_encoding`. `<binary>` images are decoded into the
  IR. Notes are emitted as footnote blocks with their text; reference backlinks
  and note numbering are not reconstructed. Writers render footnote blocks as
  visible asides/paragraphs but still declare `footnote` as a content loss.
- EPUB 3 `nav` documents are not expanded on read; only the spine reading order
  is used. The writer generates `nav.xhtml` from headings and a cover page from
  the first embedded image. OPF cover metadata is not surfaced as a separate IR
  field.
- Inline images inside text runs are dropped (`image_in_text`).
- MOBI/AZW3 tables degrade to tab-separated rows.

## Tests

- `quirewise_ebook` — registry, full basic EPUB fixture (two chapters, inline
  styles/links, nested lists, table, code, figure, quote, metadata), conversion
  through a test writer, errors, determinism, garbage input, FB2/MOBI/AZW3 reads.
- `quirewise_ebook_write` — deterministic EPUB/MOBI/AZW3 packages, header
  checks, EXTH metadata, image record embedding and the MOBI image round-trip
  (figure bytes are read back into `QwImage.data`).

## Build

```powershell
cmake -S libraries/quirewise-ebook -B .tmp/v04-ebook -G Ninja `
      -DCMAKE_BUILD_TYPE=Release `
      -DQUIREWISE_CORE_SOURCE_DIR="$PWD/libraries/quirewise-core"
cmake --build .tmp/v04-ebook
ctest --test-dir .tmp/v04-ebook --output-on-failure
```

## Register

```c
#include "quirewise/ebook/ebook.h"

QwError error;
quirewise_ebook_register_all(&error);   /* idempotent */
```
