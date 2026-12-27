/*
 * ftp_directory.cc
 *
 * The listing of a directory on an FTP server, for filesystem_ftp.cc.
 */

#include "ftp_directory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

FRESULT DirectoryOnFTP::get_entry(FileInfo &info)
{
    if (index >= children.get_elements()) {
        return FR_NO_FILE;
    }

    FileInfo *child = children[index++];
    info.copyfrom(child);
    return FR_OK;
}

/********************/
/* FTP LIST Parse   */
/********************/

static bool parse_ftp_list_line(const char *line, char *name, int namesize, uint32_t *size, bool *is_dir)
{
    *is_dir = false;
    *size = 0;
    name[0] = '\0';

    if (!line || !line[0]) {
        return false;
    }

    // Unix-style: "drwxr-xr-x  2 user group  4096 Jan 01 12:00 dirname"
    if (line[0] == 'd' || line[0] == '-' || line[0] == 'l') {
        *is_dir = (line[0] == 'd');

        // Find the filename — it's after the date/time field.
        // Skip permissions, links, owner, group, size, month, day, time/year
        // Strategy: scan from the right for the name after the last time/year field
        const char *p = line;
        int fields = 0;
        while (*p && fields < 8) {
            // skip whitespace
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            if (!*p) {
                break;
            }
            // Parse size from field 4 (0-indexed)
            if (fields == 4) {
                *size = (uint32_t)strtoul(p, NULL, 10);
            }
            // skip field content
            while (*p && *p != ' ' && *p != '\t') {
                p++;
            }
            fields++;
        }
        // skip whitespace before filename
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p) {
            // For symlinks, strip " -> target"
            const char *arrow = strstr(p, " -> ");
            int len = arrow ? (int)(arrow - p) : (int)strlen(p);
            // Trim trailing \r\n
            while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n')) {
                len--;
            }
            if (len >= namesize) {
                len = namesize - 1;
            }
            memcpy(name, p, len);
            name[len] = '\0';
            return len > 0;
        }
        return false;
    }

    // Windows-style: "01-01-24  12:00PM  <DIR>  dirname" or "01-01-24  12:00PM  12345 filename"
    if (line[0] >= '0' && line[0] <= '9') {
        const char *p = line;
        // Skip date
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        // Skip time
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        // <DIR> or size
        if (strncmp(p, "<DIR>", 5) == 0) {
            *is_dir = true;
            p += 5;
        } else {
            *size = (uint32_t)strtoul(p, NULL, 10);
        }
        while (*p && *p != ' ') p++;
        while (*p == ' ') p++;
        // Remainder is filename
        int len = (int)strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == '\n')) {
            len--;
        }
        if (len >= namesize) {
            len = namesize - 1;
        }
        memcpy(name, p, len);
        name[len] = '\0';
        return len > 0;
    }

    return false;
}

size_t DirectoryOnFTP::entry_cost(const char *name)
{
    // Two allocations, each with the allocator's own header and alignment
    const size_t overhead = 16;
    // The list doubles when it is full, and holds the old arrays until the new
    // ones are filled: at worst 3 places in use for each entry.
    const size_t place = sizeof(FileInfo *) + sizeof(uint8_t);
    return (sizeof(FileInfo) + overhead) + (strlen(name) + 1 + overhead) + 3 * place;
}

void DirectoryOnFTP::add_line(const char *line, void *context)
{
    DirectoryOnFTP *dir = (DirectoryOnFTP *)context;
    char name[128];
    uint32_t size;
    bool is_dir;

    if (!parse_ftp_list_line(line, name, sizeof(name), &size, &is_dir)) {
        return;
    }
    // Skip . and ..
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return;
    }
    if (dir->too_big) {
        return; // only read the rest of the listing, so the next command finds its own reply
    }
    size_t cost = entry_cost(name);
    if (cost > dir->budget) {
        dir->too_big = true;
        return;
    }
    dir->budget -= cost;

    FileInfo *inf = new FileInfo(name);
    inf->attrib = (is_dir) ? AM_DIR : 0;
    inf->size   = size;
    inf->fs     = dir->fs;
    get_extension(name, inf->extension, true);
    dir->children.append(inf);
}

FRESULT DirectoryOnFTP::list(FTPClient *client, const char *ftp_path)
{
    int result = client->list(ftp_path, add_line, this);
    if (too_big) {
        printf("[FTP-FS] '%s' has too many entries, gave up after %d\n", ftp_path, children.get_elements());
        return FR_NOT_ENOUGH_CORE;
    }
    if (result < 0) {
        printf("[FTP-FS] LIST '%s' failed\n", ftp_path);
        return FR_NO_PATH;
    }

    printf("[FTP-FS] '%s': %d entries\n", ftp_path, children.get_elements());
    return FR_OK;
}
