#include "quirewise/ebook/ebook.h"

/* Registers the ebook providers. */
QwStatus quirewise_ebook_register_all(QwError *error) {
    static const QwProvider *(*const providers[])(void) = {
        quirewise_epub_provider,
        quirewise_fb2_provider,
        quirewise_mobi_provider,
        quirewise_azw3_provider};
    size_t i;
    for (i = 0; i < sizeof(providers) / sizeof(providers[0]); i++) {
        int status = qw_registry_register(providers[i](), error);
        if (status != QW_STATUS_OK) {
            return status;
        }
    }
    return QW_STATUS_OK;
}
