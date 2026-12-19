#ifndef QUIREWISE_EBOOK_FB2_FORMAT_INTERNAL_H
#define QUIREWISE_EBOOK_FB2_FORMAT_INTERNAL_H

#include "../../core/format_registry.h"
#include "../../core/layout_document.h"

extern const QwFormatDescriptor qwebook_format_fb2;

int qwebook_fb2_native_open_layout(const void *data, size_t size,
                              QwInputFormat input_format,
                              const QwLegacyConvertOptions *options,
                              QwLayoutDocument *out_document,
                              QwConvertReport *report);
int qwebook_fb2_probe_native(const void *data, size_t size);

#endif
