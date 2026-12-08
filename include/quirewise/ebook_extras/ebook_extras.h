#ifndef QUIREWISE_EBOOK_EXTRAS_EBOOK_EXTRAS_H
#define QUIREWISE_EBOOK_EXTRAS_EBOOK_EXTRAS_H

/*
 * Quirewise::EbookExtras - MDX/HTMLZ/TXTZ/PMLZ readers for v0.4.
 *
 * The restored v0.3 ebook library extracts a whole dictionary/HTML/text
 * document. This T2/C provider preserves that extraction as Flow content:
 * TXTZ/PMLZ become line paragraphs, MDX/HTMLZ become an HTML code block.
 */

#include "quirewise/core/core.h"

#ifdef __cplusplus
extern "C" {
#endif

QW_API const QwProvider *quirewise_ebook_extras_provider(void);
QW_API QwStatus quirewise_ebook_extras_register(QwError *error);

#ifdef __cplusplus
}
#endif

#endif /* QUIREWISE_EBOOK_EXTRAS_EBOOK_EXTRAS_H */
