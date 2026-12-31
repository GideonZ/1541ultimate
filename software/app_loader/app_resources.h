/*
 * app_resources.h
 *
 * App loader: the memory and the files of the running app. Both are kept in a list, so that the loader can give
 * back what the app did not. One app runs at a time and the loader waits for it, so there is no lock.
 */

#ifndef APP_LOADER_APP_RESOURCES_H_
#define APP_LOADER_APP_RESOURCES_H_

#include <stddef.h>
#include <stdint.h>

// The entries of u2p_mem_api_t and u2p_fs_api_t
void *app_mem_malloc(size_t size);
void app_mem_free(void *ptr);
void *app_mem_realloc(void *ptr, size_t size);

void *app_file_open(const char *path, const char *mode);
int app_file_read(void *file, void *buf, int len);
int app_file_write(void *file, const void *buf, int len);
int app_file_seek(void *file, uint32_t pos);
int app_file_close(void *file);
int app_file_exists(const char *path);

// Closes all files and frees all memory of the app. Returns how many there were.
int app_resources_release(void);

#endif /* APP_LOADER_APP_RESOURCES_H_ */
