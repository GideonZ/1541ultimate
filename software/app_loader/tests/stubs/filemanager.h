// File manager for the host tests: files in memory.
#pragma once
#include <map>
#include <stdint.h>
#include <string.h>
#include <string>

enum FRESULT { FR_OK, FR_DISK_ERR, FR_NO_FILE = 4 };
#define FA_READ 0x01
#define FA_WRITE 0x02
#define FA_CREATE_ALWAYS 0x08

struct FileInfo
{
    FileInfo(int) {}
};

class File
{
    std::string &data;
    uint32_t pos;

  public:
    bool valid;
    bool broken;
    File(std::string &d) : data(d), pos(0), valid(true), broken(false) {}
    bool isValid(void) { return valid; }
    uint32_t get_size(void) { return data.size(); }
    FRESULT read(void *buf, uint32_t len, uint32_t *done)
    {
        *done = (pos + len > data.size()) ? data.size() - pos : len;
        memcpy(buf, data.data() + pos, *done);
        pos += *done;
        return broken ? FR_DISK_ERR : FR_OK;
    }
    FRESULT write(const void *buf, uint32_t len, uint32_t *done)
    {
        data.replace(pos, len, (const char *)buf, len);
        pos += len;
        *done = len;
        return broken ? FR_DISK_ERR : FR_OK;
    }
    FRESULT seek(uint32_t p)
    {
        if (p > data.size()) {
            return FR_DISK_ERR;
        }
        pos = p;
        return FR_OK;
    }
};

class FileManager
{
  public:
    std::map<std::string, std::string> disk;
    File *last = NULL;
    int open = 0;

    static FileManager *getFileManager(void)
    {
        static FileManager fm;
        return &fm;
    }
    FRESULT fopen(const char *path, uint8_t flags, File **file)
    {
        if (flags & FA_CREATE_ALWAYS) {
            disk[path] = "";
        } else if (!disk.count(path)) {
            return FR_NO_FILE;
        }
        *file = last = new File(disk[path]);
        open++;
        return FR_OK;
    }
    void fclose(File *file)
    {
        delete file;
        open--;
    }
    FRESULT create_dir(const char *) { return FR_OK; }
    FRESULT fstat(const char *path, FileInfo &) { return disk.count(path) ? FR_OK : FR_NO_FILE; }
};
