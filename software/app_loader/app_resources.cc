/*
 * app_resources.cc
 *
 * App loader: the memory and the files of the running app.
 */

#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "app_api.h"
#include "app_resources.h"
#include "filemanager.h"

// In front of every block handed to the app. Its size keeps the alignment of the heap.
struct AppBlock
{
    AppBlock *next;
    size_t size;
} __attribute__((aligned(16)));

struct AppFile
{
    AppFile *next;
    File *file;
};

static AppBlock *blocks = NULL;
static AppFile *files = NULL;

// The link that points to 'item', or NULL when it is not in the list
template <class T> static T **find_link(T **link, const void *item)
{
    while (*link && (*link != item)) {
        link = &(*link)->next;
    }
    return *link ? link : NULL;
}

static AppBlock **find_block(void *ptr)
{
    AppBlock **link = find_link(&blocks, (AppBlock *)ptr - 1);
    if (!link) {
        printf("App loader: %p is not a block of the app\n", ptr);
    }
    return link;
}

void *app_mem_malloc(size_t size)
{
    if (size > (size_t)-1 - sizeof(AppBlock)) {
        return NULL;
    }
    AppBlock *block = (AppBlock *)pvPortMalloc(sizeof(AppBlock) + size);
    if (!block) {
        return NULL;
    }
    block->size = size;
    block->next = blocks;
    blocks = block;
    return block + 1;
}

void app_mem_free(void *ptr)
{
    AppBlock **link = ptr ? find_block(ptr) : NULL;
    if (link) {
        AppBlock *block = *link;
        *link = block->next;
        vPortFree(block);
    }
}

void *app_mem_realloc(void *ptr, size_t size)
{
    if (!ptr) {
        return app_mem_malloc(size);
    }
    AppBlock **link = find_block(ptr);
    if (!link) {
        return NULL;
    }
    size_t old_size = (*link)->size;
    void *copy = app_mem_malloc(size);
    if (copy) {
        memcpy(copy, ptr, (old_size < size) ? old_size : size);
        app_mem_free(ptr);
    }
    return copy;
}

void *app_file_open(const char *path, const char *mode)
{
    if (!path || !mode || ((mode[0] != 'r') && (mode[0] != 'w'))) {
        return NULL;
    }
    uint8_t flags = (mode[0] == 'r') ? FA_READ : (FA_WRITE | FA_CREATE_ALWAYS);
    File *file = NULL;
    if ((FileManager::getFileManager()->fopen(path, flags, &file) != FR_OK) || !file) {
        return NULL;
    }
    AppFile *entry = new AppFile;
    entry->file = file;
    entry->next = files;
    files = entry;
    return entry;
}

// The open file behind a handle. NULL for a wrong handle, and when the drive was removed.
static File *get_file(void *handle)
{
    AppFile **link = find_link(&files, handle);
    return (link && (*link)->file->isValid()) ? (*link)->file : NULL;
}

int app_file_read(void *handle, void *buf, int len)
{
    File *file = get_file(handle);
    uint32_t done = 0;
    if (!file || !buf || (len < 0)) {
        return U2P_ERR_ARG;
    }
    return (file->read(buf, len, &done) == FR_OK) ? (int)done : U2P_ERR_IO;
}

int app_file_write(void *handle, const void *buf, int len)
{
    File *file = get_file(handle);
    uint32_t done = 0;
    if (!file || !buf || (len < 0)) {
        return U2P_ERR_ARG;
    }
    return (file->write(buf, len, &done) == FR_OK) ? (int)done : U2P_ERR_IO;
}

int app_file_seek(void *handle, uint32_t pos)
{
    File *file = get_file(handle);
    if (!file) {
        return U2P_ERR_ARG;
    }
    return (file->seek(pos) == FR_OK) ? U2P_OK : U2P_ERR_IO;
}

int app_file_close(void *handle)
{
    AppFile **link = find_link(&files, handle);
    if (!link) {
        return U2P_ERR_ARG;
    }
    AppFile *entry = *link;
    *link = entry->next;
    FileManager::getFileManager()->fclose(entry->file);
    delete entry;
    return U2P_OK;
}

int app_file_exists(const char *path)
{
    FileInfo info(128);
    return (path && (FileManager::getFileManager()->fstat(path, info) == FR_OK)) ? 1 : 0;
}

int app_resources_release(void)
{
    int count = 0;
    for (; files; count++) {
        app_file_close(files);
    }
    for (; blocks; count++) {
        app_mem_free(blocks + 1);
    }
    return count;
}
