// The part of the file manager that ftp_client.cc uses, for ftp_list_test.cpp.
#ifndef FILEMANAGER_H
#define FILEMANAGER_H
#include <stdint.h>
#include "fs_errors_flags.h"
class File
{
public:
    virtual ~File() { }
    virtual FRESULT read(void *, uint32_t, uint32_t *) = 0;
    virtual FRESULT write(const void *, uint32_t, uint32_t *) = 0;
    virtual FRESULT seek(uint32_t) = 0;
};
#endif
