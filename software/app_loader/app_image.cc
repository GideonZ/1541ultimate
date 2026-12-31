/*
 * app_image.cc
 *
 * App loader: reads a .u2a file into memory.
 */

#include <stdio.h>
#include <string.h>

#include "app_api.h"
#include "app_header.h"
#include "app_image.h"

// Smaller than a sector, so that FatFs copies the data from its own buffer. A larger read makes FatFs hand the target
// address to the disk driver, and the flash drivers of the U64 need a word aligned address there.
#define READ_BLOCK_SIZE 256

static bool read_at(File *file, uint32_t pos, void *dest, uint32_t size)
{
    if (file->seek(pos) != FR_OK) {
        return false;
    }
    uint8_t *p = (uint8_t *)dest;
    while (size > 0) {
        uint32_t block = (size < READ_BLOCK_SIZE) ? size : READ_BLOCK_SIZE;
        uint32_t done = 0;
        if ((file->read(p, block, &done) != FR_OK) || (done != block)) {
            return false;
        }
        p += block;
        size -= block;
    }
    return true;
}

static const char *read_manifest(File *file, const u2p_app_header_t &header, AppManifest &manifest)
{
    memset(&manifest, 0, sizeof(manifest));
    if (header.manifest_size == 0) {
        return NULL;
    }
    char *text = new char[header.manifest_size];
    const char *error = "cannot be read";
    if (read_at(file, header.manifest_offset, text, header.manifest_size)) {
        error = app_manifest_parse(text, header.manifest_size, manifest);
    }
    delete[] text;
    if (error) {
        printf("App loader: manifest: %s\n", error);
        return "The app manifest is not valid.";
    }
    return NULL;
}

const char *app_image_load(File *file, uint16_t arch, uint8_t *area, AppManifest &manifest, uint32_t &entry_offset)
{
    const char *read_error = "Cannot read the app file.";
    uint32_t file_size = file->get_size();

    u2p_app_header_t header;
    memset(&header, 0, sizeof(header));
    if ((file_size >= sizeof(header)) && !read_at(file, 0, &header, sizeof(header))) {
        return read_error;
    }
    const char *error = app_header_check(header, file_size, U2P_ABI_MAJOR);
    if (error) {
        return error;
    }

    u2p_app_variant_t table[U2A_MAX_VARIANTS];
    if (!read_at(file, header.variant_table_offset, table, header.variant_count * U2A_VARIANT_SIZE)) {
        return read_error;
    }
    const u2p_app_variant_t *variant;
    error = app_variant_select(table, header.variant_count, arch, file_size, variant);
    if (!error) {
        error = read_manifest(file, header, manifest);
    }
    if (error) {
        return error;
    }

    if (!read_at(file, variant->payload_offset, area, variant->payload_size)) {
        return read_error;
    }
    memset(area + variant->payload_size, 0, variant->bss_size);
    entry_offset = variant->entry_offset;
    return NULL;
}
