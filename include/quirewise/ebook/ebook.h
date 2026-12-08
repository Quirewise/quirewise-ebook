#ifndef QUIREWISE_EBOOK_EBOOK_H
#define QUIREWISE_EBOOK_EBOOK_H

/*
 * Quirewise::Ebook - the ebook providers for the v0.4 contract.
 *
 * Read: EPUB 2/3 packages into the Flow view: spine-ordered XHTML chapters
 * with headings, paragraphs, inline styles and links, lists, tables, preformatted
 * blocks, block quotes and images (referenced by package path), plus OPF
 * metadata. Reflowable books have no Fixed view.
 *
 * Repair: R1/R2 for every provider; EPUB also supports R3 (spine rebuild from
 * chapter parts when the OPF is unusable).
 *
 * Write: EPUB/MOBI/AZW3 write the same-named target; FB2 is read-only.
 */

#include "quirewise/core/core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The static EPUB provider descriptor. */
QW_API const QwProvider *quirewise_epub_provider(void);
QW_API const QwProvider *quirewise_fb2_provider(void);
QW_API const QwProvider *quirewise_mobi_provider(void);
QW_API const QwProvider *quirewise_azw3_provider(void);

/* Registers every ebook provider that is implemented. Idempotent. */
QW_API QwStatus quirewise_ebook_register_all(QwError *error);

#ifdef __cplusplus
}
#endif

#endif /* QUIREWISE_EBOOK_EBOOK_H */
