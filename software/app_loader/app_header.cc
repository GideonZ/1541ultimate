/*
 * app_header.cc
 *
 * App loader: checks the header and the variant table of a .u2a file.
 */

#include <stddef.h>

#include "app_header.h"

const char *app_header_check(const u2p_app_header_t &header, uint32_t file_size, uint16_t abi_major)
{
    if ((file_size < U2A_HEADER_SIZE) || (header.magic != U2A_MAGIC) || (header.header_size != U2A_HEADER_SIZE)) {
        return "This is not a valid app file.";
    }
    if (header.format_version != U2A_FORMAT_VERSION) {
        return "Unsupported app file format.";
    }
    if (header.api_version_min > abi_major) {
        return "This app needs a newer firmware.";
    }
    if (header.api_version_max < abi_major) {
        return "This app is too old for this firmware.";
    }
    if ((header.variant_count < 1) || (header.variant_count > U2A_MAX_VARIANTS) ||
        (header.variant_table_offset != U2A_HEADER_SIZE) ||
        (header.variant_count * U2A_VARIANT_SIZE > file_size - U2A_HEADER_SIZE)) {
        return "The app file is damaged.";
    }
    if ((header.manifest_size > 0) &&
        ((header.manifest_size > U2A_MANIFEST_MAX_SIZE) || (header.manifest_offset < U2A_HEADER_SIZE) ||
         (header.manifest_offset > file_size) || (header.manifest_size > file_size - header.manifest_offset))) {
        return "The app file is damaged.";
    }
    return NULL;
}

const char *app_variant_select(const u2p_app_variant_t *table, int count, uint16_t arch, uint32_t file_size,
                               const u2p_app_variant_t *&variant)
{
    variant = NULL;
    const u2p_app_variant_t *v = NULL;
    for (int i = 0; (i < count) && !v; i++) {
        if (table[i].arch == arch) {
            v = &table[i];
        }
    }
    if (!v) {
        return "This app has no build for this device.";
    }
    if (v->load_addr != U2A_LOAD_ADDR) {
        return "Unsupported app load address.";
    }
    if ((v->payload_size > U2A_AREA_SIZE) || (v->bss_size > U2A_AREA_SIZE - v->payload_size)) {
        return "The app is too large.";
    }
    if ((v->payload_offset > file_size) || (v->payload_size > file_size - v->payload_offset) ||
        (v->entry_offset >= v->payload_size)) {
        return "The app file is damaged.";
    }
    variant = v;
    return NULL;
}
