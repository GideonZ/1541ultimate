#ifndef TEST_ASSEMBLY_BROWSER_FIXTURE_H
#define TEST_ASSEMBLY_BROWSER_FIXTURE_H

#include "browsable.h"
#include "file_system.h"
#include "pattern.h"

// Supply a directory source without the device UI and embedded disk mount.
#define USERINTERFACE_BROWSABLE_ROOT_H_
class BrowsableQueryResult : public Browsable
{
public:
    const char *program = "FIRST.PRG";
    BrowsableQueryResult *getPath() { return this; }
};

class BrowsableDirEntry : public Browsable
{
    BrowsableQueryResult *source;
    FileInfo *info;
public:
    BrowsableDirEntry(BrowsableQueryResult *source, Browsable *, FileInfo *info, bool)
        : source(source), info(info) {}
    ~BrowsableDirEntry() { delete info; }

    IndexedList<Browsable *> *getSubItems(int &error) override
    {
        if (children.get_elements() == 0)
            children.append(new BrowsableStatic(source->program));
        return Browsable::getSubItems(error);
    }
};

class FileType
{
public:
    static FileType *getFileTypeFactory() { static FileType factory; return &factory; }
    FileType *create(BrowsableDirEntry *) { return nullptr; }
    void fetch_context_items(IndexedList<Action *> &) {}
};

class UserFileInteraction
{
public:
    static UserFileInteraction *getUserFileInteractionObject() { static UserFileInteraction interaction; return &interaction; }
    void fetch_context_items(BrowsableDirEntry *, IndexedList<Action *> &) {}
};

#endif
