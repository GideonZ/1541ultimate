#ifndef FILETYPE_U2A_H
#define FILETYPE_U2A_H

#include "browsable_root.h"
#include "filetypes.h"

// An app file: adds "Run App" to its context menu
class FileTypeU2A : public FileType
{
    static SubsysResultCode_e run_app(SubsysCommand *cmd);

  public:
    int fetch_context_items(IndexedList<Action *> &list);
    static FileType *test_type(BrowsableDirEntry *obj);
};

#endif
