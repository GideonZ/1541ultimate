#ifndef FTP_DIRECTORY_H
#define FTP_DIRECTORY_H

#include <stddef.h>
#include "directory.h"
#include "indexed_list.h"
#include "ftp_client.h"

// The most memory the entries of one directory may take, as operator new hangs
// the firmware when the heap is used up. About 5000 files. Whoever reads the
// directory copies it into larger entries, so this is well below the free heap.
#define FTP_DIR_BUDGET (512 * 1024)

class DirectoryOnFTP : public Directory
{
    int index;
    FileSystem *fs;
    size_t budget; // what is left of it
    bool too_big;  // it was exceeded: the entries are not the whole directory
    IndexedList<FileInfo *> children;

    static size_t entry_cost(const char *name);
    static void add_line(const char *line, void *context); // FTPListLine
public:
    DirectoryOnFTP(FileSystem *fs, size_t budget = FTP_DIR_BUDGET)
        : index(0), fs(fs), budget(budget), too_big(false), children(16, NULL) { }
    ~DirectoryOnFTP() {
        for(int i=0;i<children.get_elements();i++) {
            FileInfo *inf = children[i];
            if (inf) {
                delete inf;
            }
        }
    }

    // FR_NOT_ENOUGH_CORE when the directory doesn't fit in the budget
    FRESULT list(FTPClient *client, const char *path);
    FRESULT get_entry(FileInfo &info);
};

#endif
