/*
 * stream_ramfile.h
 *
 *  Created on: December 26, 2022
 *      Author: Gideon
 * 
 * This is a variant on the stream_textlog, but is capable of growing
 * and returning the data in blocks until depleted.
 */

#ifndef IO_STREAM_STREAM_RAMFILE_H_
#define IO_STREAM_STREAM_RAMFILE_H_

#include "small_printf.h"
#include "mystring.h"
#include <new>
#include <stdlib.h>
#include <string.h>

class StreamRamFile
{
    static void _put(char c, void **param) {
    	StreamRamFile *rf = (StreamRamFile *)param;
        rf->charout(c);
    }

    // Keep the link in the block so growing the file needs no separate index allocation.
    struct Block {
        Block *next;
        char data[];
    };
    Block *first;
    Block *write_block;
    Block *read_block;
    int blocksize;
    int write_offset;
    int read_offset;
    int length;
    bool fallible;
    bool failed;
    mstring filename;

    bool addBlock() {
        size_t size = sizeof(Block) + blocksize;
        char *storage = fallible ? (char *)malloc(size) : new char[size];
        if (!storage) {
            failed = true;
            return false;
        }
        Block *block = new (storage) Block{NULL};
        if (write_block) {
            write_block->next = block;
        } else {
            first = block;
        }
        if (!read_block) {
            read_block = block;
        }
        write_block = block;
        write_offset = 0;
        return true;
    }

public:
    StreamRamFile(int blocksize, bool fallible = false)
        : first(NULL), write_block(NULL), read_block(NULL), blocksize(blocksize),
          write_offset(0), read_offset(0), length(0), fallible(fallible), failed(false) {
        addBlock();
    }

    ~StreamRamFile() {
        while (first) {
            Block *block = first;
            first = block->next;
            if (fallible) {
                free(block);
            } else {
                delete[] (char *)block;
            }
        }
    }

    bool allocationFailed() const { return failed; }

    void setFileName(const char *fn)
    {
        filename = fn;
    }

    const char *getFileName(void)
    {
        if (filename.length()) {
            return filename.c_str();
        }
        return NULL;
    }

    int getLength(void) {
        return length;
    }

    void charout(char c)
    {
        if (failed || (write_offset == blocksize && !addBlock())) {
            return;
        }
        write_block->data[write_offset++] = c;
        length++;
    }

    int format_ap(const char *fmt, va_list ap) {
        return _my_vprintf(StreamRamFile :: _put, (void **)this, fmt, ap);
    }

    int format(const char *fmt, ...) {
        va_list ap;
        int ret;

        va_start(ap, fmt);
        ret = _my_vprintf(StreamRamFile :: _put, (void **)this, fmt, ap);
        va_end(ap);

        return (ret);
    }

    void write(uint8_t *buffer, int len)
    {
        while (len && !failed) {
            if (write_offset == blocksize && !addBlock()) {
                return;
            }
            int avail = blocksize - write_offset;
            int current = avail > len ? len : avail;
            memcpy(write_block->data + write_offset, buffer, current);
            length += current;
            write_offset += current;
            buffer += current;
            len -= current;
        }
    }

    int read(char *buf, int len)
    {
        if (!read_block) {
            return 0;
        }
        int limit = (read_block == write_block) ? write_offset : blocksize;
        int avail = limit - read_offset;
        if (avail < len) {
            len = avail;
        }
        memcpy(buf, read_block->data + read_offset, len);
        read_offset += len;
        if (read_offset == limit) {
            read_block = read_block->next;
            read_offset = 0;
        }
        return len;
    }

    void reset_read(void)
    {
        read_block = first;
        read_offset = 0;
    }

    int copy_from(StreamRamFile *src)
    {
        int total;
        src->reset_read();
        int len = total = src->getLength();
        char buffer[128];
        while(len) {
            int transferred = src->read(buffer, 128);
            write((uint8_t *)buffer, transferred);
            len -= transferred;
        }
        return total;
    }
};


#endif /* IO_STREAM_STREAM_RAMFILE_H_ */
