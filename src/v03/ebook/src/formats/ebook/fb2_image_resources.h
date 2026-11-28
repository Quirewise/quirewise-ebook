#ifndef QUIREWISE_EBOOK_FB2_IMAGE_RESOURCES_INTERNAL_H
#define QUIREWISE_EBOOK_FB2_IMAGE_RESOURCES_INTERNAL_H

#include "../../core/text_buffer.h"
#include "../../core/xml_parser.h"

int qwebook_fb2_append_embedded_image_html(QwTextBuffer *buffer, QwXmlNode *root,
                                      QwXmlNode *image, int *render_error);

#endif
