#include <string.h>

#include "app_loader.h"
#include "filetype_u2a.h"

// tester instance
FactoryRegistrator<BrowsableDirEntry *, FileType *> tester_u2a(FileType::getFileTypeFactory(), FileTypeU2A::test_type);

FileType *FileTypeU2A::test_type(BrowsableDirEntry *obj)
{
    return (strcmp(obj->getInfo()->extension, "U2A") == 0) ? new FileTypeU2A() : NULL;
}

int FileTypeU2A::fetch_context_items(IndexedList<Action *> &list)
{
    list.append(new Action("Run App", FileTypeU2A::run_app, 0));
    return 1;
}

SubsysResultCode_e FileTypeU2A::run_app(SubsysCommand *cmd)
{
    mstring path = cmd->path;
    if (path.length() && (path.c_str()[path.length() - 1] != '/')) {
        path += "/";
    }
    path += cmd->filename;
    return app_loader_run(cmd->user_interface, path.c_str(), NULL, NULL);
}
