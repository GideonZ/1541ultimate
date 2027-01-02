// Stands in for filesystem/file.h in the host test of update_unattended.h:
// a file that is a block of memory, and that can be made to read short.
#ifndef FILE_H
#define FILE_H

#include <stdint.h>
#include <string.h>

typedef int FRESULT;
#define FR_OK 0

class File
{
    const uint8_t *data;
    uint32_t size;
    uint32_t pos;
public:
    uint32_t fail_at; // reads stop short here

    File(const uint8_t *data, uint32_t size) : data(data), size(size), pos(0), fail_at(0xFFFFFFFF) { }

    FRESULT read(void *buffer, uint32_t len, uint32_t *transferred)
    {
        uint32_t end = (size < fail_at) ? size : fail_at;
        uint32_t now = (pos + len > end) ? ((pos < end) ? end - pos : 0) : len;
        memcpy(buffer, data + pos, now);
        pos += now;
        *transferred = now;
        return FR_OK;
    }
};

#endif
