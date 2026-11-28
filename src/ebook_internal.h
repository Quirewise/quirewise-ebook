#ifndef QUIREWISE_EBOOK_INTERNAL_H
#define QUIREWISE_EBOOK_INTERNAL_H

/*
 * Private ebook helpers shared by the providers. Not installed.
 */

#include "quirewise/core/core.h"

/* EPUB writer: Flow -> EPUB 3 package. */
int qw_epub_write(const QwProvider *provider, const QwDocument *document,
                  const QwWriteOptions *options, QwSink *sink,
                  QwReport *report);

/* MOBI/AZW3 writer: Flow -> PalmDB/MOBI package. `version` is 6 for MOBI and
 * 8 for AZW3; the provider id selects it. */
int qw_mobi_write(const QwProvider *provider, const QwDocument *document,
                  const QwWriteOptions *options, QwSink *sink,
                  QwReport *report);

#endif /* QUIREWISE_EBOOK_INTERNAL_H */
