#include <stdio.h>
#include "path.h"
#include "filemanager.h"
#include "embedded_fs.h"
#include "file_device.h"
#include "pattern.h"
#include <cctype>
#include <strings.h>

namespace {

const int kManagedTempMaxFiles = 10;

bool path_starts_with_ci(const char *path, const char *prefix)
{
    return strncasecmp(path, prefix, strlen(prefix)) == 0;
}

void sanitize_temp_name(const char *suggested_name, char *buffer, size_t buffer_size)
{
    if (!buffer_size) {
        return;
    }
    buffer[0] = 0;
    if (!suggested_name) {
        return;
    }
    while ((*suggested_name == '.') || (*suggested_name == '/') || (*suggested_name == '\\')) {
        suggested_name++;
    }
    strncpy(buffer, suggested_name, buffer_size - 1);
    buffer[buffer_size - 1] = 0;
    fix_filename(buffer);
}

void append_temp_name(mstring &buffer, const char *name, uint32_t suffix)
{
    if (!suffix) {
        buffer += name;
        return;
    }

    const char *dot = strrchr(name, '.');
    if (!dot || (dot == name)) {
        dot = name + strlen(name);
    }
    for (const char *p = name; p < dot; p++) {
        buffer += *p;
    }
    buffer += "_";
    buffer += (int)suffix;
    buffer += dot;
}

}

void FileManager::get_temp_directory_path(const char *category, mstring &directory_out)
{
    directory_out = "/Temp";
    if (!temp_use_cache_subfolder_enabled) {
        return;
    }
    directory_out += "/cache";
    if (category && category[0]) {
        directory_out += "/";
        directory_out += category;
    }
}

FRESULT FileManager::ensure_temp_directory(const char *category, mstring &directory_out)
{
    directory_out = "/Temp";
    if (!temp_use_cache_subfolder_enabled) {
        return FR_OK;
    }
    directory_out += "/cache";
    FRESULT fres = create_dir(directory_out.c_str());
    if ((fres != FR_OK) && (fres != FR_EXIST)) {
        return fres;
    }
    if (category && category[0]) {
        directory_out += "/";
        directory_out += category;
        fres = create_dir(directory_out.c_str());
        if ((fres != FR_OK) && (fres != FR_EXIST)) {
            return fres;
        }
    }
    return FR_OK;
}

FRESULT FileManager::build_temp_path(const char *category, const char *suggested_name, uint32_t seq, bool unique_name,
        uint32_t suffix, bool create_dirs, mstring &canonical_path_out)
{
    mstring directory;
    FRESULT fres = FR_OK;
    if (create_dirs) {
        fres = ensure_temp_directory(category, directory);
        if (fres != FR_OK) {
            return fres;
        }
    } else {
        get_temp_directory_path(category, directory);
    }

    char sanitized[128];
    sanitize_temp_name(suggested_name, sanitized, sizeof(sanitized));

    canonical_path_out = directory;
    canonical_path_out += "/";
    if (unique_name) {
        if (sanitized[0]) {
            append_temp_name(canonical_path_out, sanitized, suffix);
        } else {
            char seq_buf[16];
            sprintf(seq_buf, "temp%04x", (unsigned int)seq);
            canonical_path_out += seq_buf;
            if (suffix) {
                canonical_path_out += "_";
                canonical_path_out += (int)suffix;
            }
        }
    } else if (sanitized[0]) {
        canonical_path_out += sanitized;
    } else {
        char seq_buf[16];
        sprintf(seq_buf, "temp%04x", (unsigned int)seq);
        canonical_path_out += seq_buf;
    }
    return FR_OK;
}

ManagedTempEntry *FileManager::find_managed_temp_entry(const char *path)
{
    if (!path) {
        return NULL;
    }
    for (int i = 0; i < managed_temp_entries.get_elements(); i++) {
        ManagedTempEntry *entry = managed_temp_entries[i];
        if (entry && (strcasecmp(entry->path.c_str(), path) == 0)) {
            return entry;
        }
    }
    return NULL;
}

bool FileManager::is_path_under_managed_root(const char *path)
{
    if (!path) {
        return false;
    }
    const char *root = temp_use_cache_subfolder_enabled ? "/Temp/cache/" : "/Temp/";
    return path_starts_with_ci(path, root);
}

void FileManager::note_managed_temp_open(File *file)
{
    if (managed_temp_entries.get_elements() == 0) {
        return;
    }
    const char *path = file ? file->get_path() : NULL;
    if (!is_path_under_managed_root(path)) {
        return;
    }
    ManagedTempEntry *entry = find_managed_temp_entry(path);
    if (entry) {
        entry->open_count++;
    }
}

void FileManager::note_managed_temp_deleted(const char *path)
{
    ManagedTempEntry *entry = find_managed_temp_entry(path);
    if (!entry) {
        return;
    }
    managed_temp_entries.remove(entry);
    delete entry;
}

void FileManager::note_managed_temp_renamed(const char *old_path, const char *new_path)
{
    ManagedTempEntry *entry = find_managed_temp_entry(old_path);
    if (!entry) {
        return;
    }

    if (is_path_under_managed_root(new_path)) {
        entry->path = new_path;
        return;
    }
    managed_temp_entries.remove(entry);
    delete entry;
}

void FileManager::enforce_temp_limits(void)
{
    if (!temp_auto_cleanup_enabled) {
        return;
    }

    while (1) {
        IndexedList<ManagedTempEntry *> failed_candidates(4, NULL);

        while (1) {
        lock();
        const int total_entries = managed_temp_entries.get_elements();
        const int excess_entries = total_entries - kManagedTempMaxFiles;

        if (excess_entries <= 0) {
            unlock();
            return;
        }

        ManagedTempEntry *candidate = NULL;
        int active_index = 0;
        for (int i = 0; i < total_entries; i++) {
            ManagedTempEntry *entry = managed_temp_entries[i];
            if (!entry) {
                continue;
            }
            if ((active_index < excess_entries) && (entry->open_count == 0)) {
                bool skip_candidate = false;
                for (int j = 0; j < failed_candidates.get_elements(); j++) {
                    if (failed_candidates[j] == entry) {
                        skip_candidate = true;
                        break;
                    }
                }
                if (skip_candidate) {
                    active_index++;
                    continue;
                }
                candidate = entry;
                break;
            }
            active_index++;
        }

        if (candidate) {
            mstring candidate_path = candidate->path;
            unlock();
            FRESULT fres = delete_file(candidate_path.c_str());
            if (fres == FR_OK) {
                break;
            }
            if (fres == FR_NO_FILE) {
                lock();
                note_managed_temp_deleted(candidate_path.c_str());
                unlock();
                break;
            }
            failed_candidates.append(candidate);
            if (failed_candidates.get_elements() >= excess_entries) {
                return;
            }
            continue;
        }

        int remaining_count = excess_entries;
        bool marked_any = false;
        active_index = 0;

        for (int i = 0; i < total_entries; i++) {
            ManagedTempEntry *entry = managed_temp_entries[i];
            if (!entry) {
                continue;
            }
            if (active_index >= excess_entries) {
                break;
            }
            active_index++;
            if ((entry->open_count == 0) || entry->delete_on_last_close) {
                continue;
            }
            entry->delete_on_last_close = true;
            marked_any = true;
            remaining_count--;
            if (remaining_count <= 0) {
                break;
            }
        }
        if (!marked_any) {
            unlock();
            return;
        }
        unlock();
        return;
        }
    }
}

void FileManager::release_mount_point(MountPoint *mp)
{
    if (!mp) {
        return;
    }
    fclose(mp->get_file());
    delete mp;
}

FRESULT FileManager::get_temp_path(const char *category, const char *suggested_name, mstring *canonical_path_out)
{
    if (!canonical_path_out) {
        return FR_INVALID_OBJECT;
    }
    return build_temp_path(category, suggested_name, next_temp_seq, false, 0, false, *canonical_path_out);
}

FRESULT FileManager::create_temp_file(const char *category, const char *suggested_name, uint8_t open_flags, File **file,
        mstring *canonical_path_out)
{
    if (!file) {
        return FR_INVALID_OBJECT;
    }

    lock();
    const uint32_t seq = next_temp_seq++;
    const bool track_managed_temp = temp_auto_cleanup_enabled;
    mstring canonical_path;
    FRESULT fres = FR_OK;
    uint32_t suffix = 0;
    bool enforce_limits = false;

    if (open_flags & FA_CREATE_ALWAYS) {
        open_flags &= ~FA_CREATE_ALWAYS;
        open_flags |= FA_CREATE_NEW;
    }

    while (1) {
        fres = build_temp_path(category, suggested_name, seq, true, suffix, true, canonical_path);
        if (fres != FR_OK) {
            *file = NULL;
            unlock();
            return fres;
        }

        fres = fopen(canonical_path.c_str(), open_flags, file);
        if (fres == FR_EXIST) {
            suffix++;
            continue;
        }
        if (fres != FR_OK) {
            unlock();
            return fres;
        }

        if (track_managed_temp) {
            ManagedTempEntry *entry = new ManagedTempEntry;
            entry->path = canonical_path;
            entry->open_count = 1;
            entry->delete_on_last_close = false;
            managed_temp_entries.append(entry);
            enforce_limits = managed_temp_entries.get_elements() > kManagedTempMaxFiles;
        }

        if (canonical_path_out) {
            *canonical_path_out = canonical_path;
        }
        break;
    }

    unlock();
    if (enforce_limits) {
        enforce_temp_limits();
    }
    return FR_OK;
}

FRESULT FileManager::save_temp_file(const char *category, const char *suggested_name, const uint8_t *data, uint32_t len,
        mstring *canonical_path_out)
{
    File *file = NULL;
    mstring path;
    FRESULT fres = create_temp_file(category, suggested_name, FA_WRITE | FA_CREATE_ALWAYS, &file, &path);
    if (fres != FR_OK) {
        return fres;
    }
    uint32_t written = 0;
    fres = file->write(data, len, &written);
    fclose(file);
    if ((fres != FR_OK) || (written != len)) {
        delete_file(path.c_str());
        return (fres != FR_OK) ? fres : FR_DISK_ERR;
    }
    if (canonical_path_out) {
        *canonical_path_out = path;
    }
    return FR_OK;
}

void FileManager::invalidate(CachedTreeNode *o)
{
    MountPoint *m;
    File *f;
    mstring pathString;
    const char *pathStringC;
    int len;

    pathStringC = o->get_full_path(pathString);
    len = strlen(pathStringC);
    printf("Invalidate event on %s.. Checking %d mountpoints.\n", o->get_file_info()->lfname,
            mount_points.get_elements());

    for (int i = 0; i < mount_points.get_elements();) {
        m = mount_points[i];
        if (!m) { // should never occur
            printf("INTERR: null pointer in mount point list.\n");
            i++;
            continue;
        }
        f = m->get_file();
        printf("%2d. %s\n", i, f->get_path());
        if (strncmp(f->get_path(), pathStringC, len) == 0) {
            printf("Match!\n");
            // Unlist the mount before releasing it: closing its backing file can delete that file,
            // which walks mount_points and would dereference this mount's freed file. The release
            // may also drop other mounts, so rescan from the start.
            mount_points.remove(m);
            release_mount_point(m);
            i = 0;
        } else {
            i++;
        }
    }

    printf("Invalidate event on %s.. Checking %d files.\n", o->get_file_info()->lfname, open_file_list.get_elements());
    for (int i = 0; i < open_file_list.get_elements(); i++) {
        f = open_file_list[i];
        if (!f) { // should never occur
            printf("INTERR: null pointer in list.\n");
            continue;
        }
        else if (!(f->isValid())) { // already invalidated.
            continue;
        }
        printf("%2d. %s\n", i, f->get_path());
        if (strncmp(f->get_path(), pathStringC, len) == 0) {
            printf("Match!\n");
            f->invalidate();
        }
    }

    // if the node is in root, the remove_root_node shall be called.
    o->cleanup_children();
    printf("Invalidation complete.\n");
}

void FileManager::remove_from_parent(CachedTreeNode *o)
{
    CachedTreeNode *par;
    par = o->parent;
    if (par && (par != root)) {
        printf("Removing %s from %s\n", o->get_name(), par->get_name());
        par->children.remove(o);
    }
}

bool FileManager::is_path_writable(Path *p)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(p);
    FRESULT res = find_pathentry(pathInfo, true);
    if (res != FR_OK) {
        return false; // no other way to say it failed
    }
    return pathInfo.getLastInfo()->is_writable();
}

bool FileManager::is_path_valid(Path *p)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(p);
    FRESULT res = find_pathentry(pathInfo, true);
    return (res == FR_OK);
}

bool FileManager::is_path_valid(const char *p, FileInfo *inf)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(p);
    FRESULT res = find_pathentry(pathInfo, true);
    if ((res == FR_OK) && (inf != NULL)) {
        // if success, we can copy the file info to the output to get more info
        inf->copyfrom(pathInfo.getLastInfo());
    }
    return (res == FR_OK);
}

void FileManager::get_display_string(Path *p, const char *filename, char *buffer, int width)
{
    CachedTreeNode *n = root;

    for (int i = 0; i < p->getDepth(); i++) {
        n = n->find_child(p->getElement(i));
        if (!n) {
            strncpy(buffer, "Invalid path", width);
            return;
        }
    }
    n = n->find_child(filename);
    if (!n) {
        snprintf(buffer, width, "Invalid entry %s", filename);
        return;
    }
    n->get_display_string(buffer, width);
}

// A directory handed out by open_directory(). Its file system is listed in
// open_directory_fs until the directory is deleted, so the mount cache does not release
// a disk image that a directory is still being read from: the Software IEC keeps a
// listing's directory open across bus reads, while other channels enter other images.
class ManagedDirectory : public Directory
{
    FileManager *fm;
    FileSystem *fs;
    Directory *dir;
public:
    ManagedDirectory(FileManager *m, FileSystem *f, Directory *d) : fm(m), fs(f), dir(d) {
        fm->open_directory_fs.append(fs); // open_directory() holds the lock
    }
    ~ManagedDirectory() {
        fm->lock();
        delete dir;
        fm->open_directory_fs.remove(fs);
        fm->unlock();
    }
    FRESULT get_entry(FileInfo &info) { return dir->get_entry(info); }
};

FRESULT FileManager::open_directory(const char *path, Directory **dir, FileInfo *info)
{
    *dir = NULL;
    lock();

    PathInfo pathInfo(rootfs);
    pathInfo.init(path);
    FRESULT res = find_pathentry(pathInfo, true);
    if (res != FR_OK) {
        unlock();
        return res;
    }
    if (info) {
        // if info is given, copy the file info to it
        info->copyfrom(pathInfo.getLastInfo());
    }
    FileSystem *fs = pathInfo.getLastInfo()->fs;
    res = fs->dir_open(pathInfo.getPathFromLastFS(), dir);
    if ((res == FR_OK) && *dir) {
        *dir = new ManagedDirectory(this, fs, *dir);
    }
    unlock();
    return res;
}

// get_directory() fills the list with copies it hands to the caller, so the
// list and its contents have to be freed separately. Deleting only the list
// strands every FileInfo in it, each one carrying its own name buffer.
static void delete_directory_list(IndexedList<FileInfo *> *list)
{
    for (int i = 0; i < list->get_elements(); i++) {
        delete (*list)[i];
    }
    delete list;
}

// Hidden files, and those whose name starts with a dot, are only listed when asked for.
FRESULT FileManager::get_directory(Path *p, IndexedList<FileInfo *> &target, const char *matchPattern, bool hidden)
{
    lock();

    PathInfo pathInfo(rootfs);
    pathInfo.init(p);
    FRESULT res = find_pathentry(pathInfo, true);
    if (res != FR_OK) {
        unlock();
        return res;
    }
    Directory *dir;
    FileSystem *fs = pathInfo.getLastInfo()->fs;
    res = fs->dir_open(pathInfo.getPathFromLastFS(), &dir);
    FileInfo info(INFO_SIZE);
    if (res == FR_OK) {
        while (1) {
            res = dir->get_entry(info);
            if (res != FR_OK)
                break;
            if (!hidden && ((info.lfname[0] == '.') || (info.attrib & AM_HID)))
                continue; // skip files to be hidden.
            if (!strcmp(info.lfname, ".") || !strcmp(info.lfname, ".."))
                continue; // the directory itself and its parent
            if (matchPattern && (strlen(matchPattern) > 0) && !pattern_match(matchPattern, info.lfname, false)) {
                continue;
            }
            target.append(new FileInfo(info));
        }
        delete dir;
    }
    unlock();
    if (fs->needs_sorting()) {
        target.sort(FileInfo::compare);
    }
    return FR_OK;
}

FRESULT FileManager::print_directory(const char *path)
{
    FileSystem *fs = 0;
    printf("*** %s ***\n", path);
    PathInfo pathInfo(rootfs);
    pathInfo.init(path);

    FRESULT fres = find_pathentry(pathInfo, true);
//	pathInfo.dumpState("Resulting");

    if (fres != FR_OK) {
        printf("%s\n***\n", FileSystem::get_error_string(fres));
    }
    else {
        Directory *dir;
        FileInfo info(INFO_SIZE);
        fs = pathInfo.getLastInfo()->fs;
        fres = fs->dir_open(pathInfo.getPathFromLastFS(), &dir);
        if (fres == FR_OK) {
            while (1) {
                fres = dir->get_entry(info);
                if (fres != FR_OK)
                    break;
                printf("%60s (%s [%02x]) %10d\n", info.lfname, (info.attrib & AM_DIR) ? "DIR " : "FILE", info.attrib, info.size);
            }
            delete dir;
        }
        printf("***\n");
    }

    return fres;
}

FRESULT FileManager::fopen(Path *path, const char *filename, uint8_t flags, File **file)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path, filename);

    lock();
    // now do the actual thing
    FRESULT res = fopen_impl(pathInfo, flags, file);

    unlock();
    return res;
}

FRESULT FileManager::fopen(const char *path, const char *filename, uint8_t flags, File **file)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path, filename);

    lock();
    // now do the actual thing
    FRESULT res = fopen_impl(pathInfo, flags, file);

    unlock();
    return res;
}

FRESULT FileManager::fopen(const char *pathname, uint8_t flags, File **file)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(pathname);

    lock();
    // now do the actual thing
    FRESULT res = fopen_impl(pathInfo, flags, file);

    unlock();
    return res;
}

FRESULT FileManager::find_pathentry(PathInfo &pathInfo, bool open_mount)
{
    // pass complete path to the file system's "walk path" function. This function
    // attempts to search through its directory entries. There are various cases:

    // * Entry not found. No match, return status only
    // * Entry not found. Last entry is a valid directory. This is a valid situation for file create.
    // * Entry found. Return: FileInfo structure of entry. This might be an invalid situation when existing files should not get overwritten.
    // * Search terminated. Entry is a file, but there are more entries in the path. Return file info, and remaining path
    // * Search terminated. Entry is a mount point, and the remaining path should be searched in the resulting file system. Return file system and remaining path.

    // printf("FileManager :: find_pathentry('%s', %d)\n", filepath, open_mount);

    bool ready = false;
    FileSystem *fs = pathInfo.getLastInfo()->fs;
    MountPoint *mp;
    mstring pathFromFSRoot;
    mstring dirFromFSRoot;

    FRESULT fres = FR_OK;
    while (!ready) {
        ready = true;

        PathStatus_t ps = fs->walk_path(pathInfo);
        switch (ps) {
            case e_DirNotFound:
                fres = FR_NO_PATH;
                break;
            case e_EntryNotFound:
                fres = FR_NO_FILE;
                break;
            case e_EntryFound:
                fres = FR_OK;
                // we end on a file, and we're requested to force open it
                if (open_mount && !(pathInfo.last->attrib & AM_DIR)) {
                    mp = find_mount_point(pathInfo.getSubPath(), pathInfo.last);
                    if (mp) {
                        fs = mp->get_embedded()->getFileSystem();
                        pathInfo.enterFileSystem(fs);
                    }
                    else {
                        fres = FR_NO_FILESYSTEM;
                    }
                }
                break;
            case e_TerminatedOnFile:
                mp = find_mount_point(pathInfo.getSubPath(), pathInfo.last);
                if (mp) {
                    fs = mp->get_embedded()->getFileSystem();
                    pathInfo.enterFileSystem(fs);
                    ready = false;
                }
                else {
                    fres = FR_NO_FILESYSTEM;
                }
                break;
            case e_TerminatedOnMount:
                fs = pathInfo.last->fs;
                pathInfo.enterFileSystem(fs);
                ready = !pathInfo.hasMore();
                break;
            default:
                break;
        }
    }

    return fres;
}

FRESULT FileManager::fopen_impl(PathInfo &pathInfo, uint8_t flags, File **file)
{
    // Reset output file pointer
    *file = NULL;

    FRESULT fres = find_pathentry(pathInfo, false);

    if (fres == FR_NO_PATH)
        return fres;

    if ((fres == FR_OK) && (flags & FA_CREATE_NEW)) {
        return FR_EXIST;
    }

    bool create = (flags & FA_CREATE_NEW) && (fres == FR_NO_FILE);
    create |= (flags & FA_CREATE_ALWAYS) && (fres == FR_OK);
    create |= (flags & FA_CREATE_ALWAYS) && (fres == FR_NO_FILE);
    create |= (flags & FA_OPEN_ALWAYS) && (fres == FR_NO_FILE);

    // If the file should not be created, it should exist
    if ((fres != FR_OK) && (!create))
        return fres;

    if (fres == FR_NO_FILE) {
        // An unresolved alias must not turn creation into an unchecked overwrite.
        flags = (flags & ~(FA_CREATE_ALWAYS | FA_OPEN_ALWAYS)) | FA_CREATE_NEW;
    }

    FileSystem *fs = pathInfo.getLastInfo()->fs;
    FileInfo *relativeDir = 0;
    mstring workpath;

    if (flags & (FA_WRITE | FA_CREATE_NEW | FA_CREATE_ALWAYS | FA_OPEN_ALWAYS)) {
        mstring full_path;
        pathInfo.workPath.getTail(0, full_path);
        discard_mounts_of_file(full_path.c_str());
        for (int i = 0; i < mount_points.get_elements(); i++) {
            MountPoint *mp = mount_points[i];
            if (mp && mp->get_file() &&
                !strcasecmp(mp->get_file()->get_path(), full_path.c_str()) && !is_mount_evictable(mp)) {
                // Reject before opening: CREATE_ALWAYS can truncate the backing image.
                return FR_LOCKED;
            }
        }
    }

    fres = fs->file_open(pathInfo.getPathFromLastFS(), flags, file);
    if (fres == FR_OK) {
        open_file_list.append(*file);
        (*file)->write_intent = ((flags & FA_WRITE) != 0);
        pathInfo.workPath.getTail(0, (*file)->get_path_reference());
        note_managed_temp_open(*file);
        if (create) {
            const char *pathstring = pathInfo.getFullPath(workpath, -1);
            sendEventToObservers(eRefreshDirectory, pathstring, "");
        }
    }
    return fres;
}

FRESULT FileManager::get_free(Path *path, uint32_t &free, uint32_t &cluster_size)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path);
    lock();
    FRESULT fres = find_pathentry(pathInfo, true);
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    FileInfo *inf = pathInfo.getLastInfo();
    if (!inf || !(inf->fs)) {
        unlock();
        return FR_NO_FILESYSTEM;
    }
    fres = inf->fs->get_free(&free, &cluster_size);

    unlock();
    return fres;
}

FRESULT FileManager::get_total(Path *path, uint32_t &total, uint32_t &cluster_size)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path);
    lock();
    FRESULT fres = find_pathentry(pathInfo, true);
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    FileInfo *inf = pathInfo.getLastInfo();
    if (!inf || !(inf->fs)) {
        unlock();
        return FR_NO_FILESYSTEM;
    }
    fres = inf->fs->get_total(&total, &cluster_size);

    unlock();
    return fres;
}

// The sector functions take the lock like every other entry point: find_pathentry() can
// mount and evict disk images, which changes mount_points under another task.
FRESULT FileManager::fs_read_sector(Path *path, uint8_t *buffer, int track, int sector)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path);
    lock();
    FRESULT fres = find_pathentry(pathInfo, true);
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    FileInfo *inf = pathInfo.getLastInfo();
    if (!inf || !(inf->fs)) {
        unlock();
        return FR_NO_FILESYSTEM;
    }
    fres = inf->fs->sync();
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    fres = inf->fs->read_sector(buffer, track, sector);
    unlock();
    return fres;
}

FRESULT FileManager::fs_write_sector(Path *path, uint8_t *buffer, int track, int sector)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path);
    lock();
    FRESULT fres = find_pathentry(pathInfo, true);
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    FileInfo *inf = pathInfo.getLastInfo();
    if (!inf || !(inf->fs)) {
        unlock();
        return FR_NO_FILESYSTEM;
    }
    fres = inf->fs->sync();
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    fres = inf->fs->write_sector(buffer, track, sector);
    unlock();
    return fres;
}

FRESULT FileManager::fs_allocate_sector(Path *path, int &track, int &sector, bool alloc)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path);
    lock();
    FRESULT fres = find_pathentry(pathInfo, true);
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    FileInfo *inf = pathInfo.getLastInfo();
    if (!inf || !(inf->fs)) {
        unlock();
        return FR_NO_FILESYSTEM;
    }
    fres = inf->fs->allocate_sector(track, sector, alloc);
    if (fres == FR_OK) {
        fres = inf->fs->sync();
    }
    unlock();
    return fres;
}

FRESULT FileManager::fstat(Path *path, const char *filename, FileInfo &info)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path, filename);

    lock();
    FRESULT fres = find_pathentry(pathInfo, false);
    unlock();

    if (fres != FR_OK) {
        return fres;
    }
    info.copyfrom(pathInfo.getLastInfo());

    return FR_OK;
}

FRESULT FileManager::fstat(const char *path, const char *filename, FileInfo &info)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path, filename);
    lock();
    FRESULT fres = find_pathentry(pathInfo, false);
    unlock();
    if (fres != FR_OK) {
        return fres;
    }
    info.copyfrom(pathInfo.getLastInfo());
    return FR_OK;
}

FRESULT FileManager::fstat(const char *pathname, FileInfo &info)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(pathname);
    lock();
    FRESULT fres = find_pathentry(pathInfo, false);
    unlock();
    if (fres != FR_OK) {
        return fres;
    }
    info.copyfrom(pathInfo.getLastInfo());
    return FR_OK;
}

void FileManager::fclose(File *f)
{
    bool delete_on_last_close = false;
    bool enforce_after_close = false;
    mstring delete_path;
    bool publish_dir = false;
    mstring changed_dir;

    lock();
    if (f->get_file_system()) {
        // printf("Closing %s...\n", inf->lfname);
    }
    else {
        printf("ERR: Closing invalidated file.\n");
    }
//	printf("CLOSE '%s'\n", f->get_path());
    const char *path = f->get_path();
    if (f->write_intent) {
        // A file that was created announced itself while it was still empty; its
        // size only becomes final in the close below. Remember the directory now,
        // because close() destroys the file object.
        Path file_path;
        file_path.cd(path);
        file_path.getHead(changed_dir);
        publish_dir = true;
    }
    if ((managed_temp_entries.get_elements() > 0) && is_path_under_managed_root(path)) {
        ManagedTempEntry *entry = find_managed_temp_entry(path);
        if (entry) {
            if (entry->open_count > 0) {
                entry->open_count--;
            }
            if (entry->open_count == 0) {
                if (entry->delete_on_last_close) {
                    delete_on_last_close = true;
                    delete_path = entry->path;
                } else {
                    enforce_after_close = true;
                }
            }
        }
    }
    if (f->write_intent) {
        discard_mounts_of_file(path);
    }
    open_file_list.remove(f);
    f->close();
    if (publish_dir) {
        sendEventToObservers(eRefreshDirectory, changed_dir.c_str(), "");
    }
    unlock();

    if (delete_on_last_close) {
        delete_file(delete_path.c_str());
    } else if (enforce_after_close) {
        enforce_temp_limits();
    }
}

void FileManager::add_root_entry(CachedTreeNode *obj)
{
    lock();
    root->children.append(obj);
    obj->parent = root;
    sendEventToObservers(eNodeAdded, "/", obj->get_name());
    unlock();
}

void FileManager::remove_root_entry(CachedTreeNode *obj)
{
    lock();
    invalidate(obj); // cleanup all file references that are dependent on this node
    remove_from_parent(obj);
    sendEventToObservers(eNodeRemoved, "/", obj->get_name());
    root->children.remove(obj);
    unlock();
}

// How many disk images stay mounted. Entering an image costs about 5 KB -- the
// FatFs handle on the image file plus the embedded filesystem wrappers -- and
// nothing releases it, so browsing a collection used to consume that per image
// without bound. Eight covers any realistic working set; the cache still pays
// for itself, since re-entering a mounted image allocates nothing.
#define MOUNT_CACHE_MAX 8

// Whether this mount can be released without pulling the ground from under
// something that is using it. Two ways it can be in use:
//
//  - a File is open inside it, so its filesystem is still being read or
//    written. Note the browser merely listing a directory does NOT hold a
//    file open, which is why the recency rule below matters as much as this.
//  - it hosts another mount: an image inside an image. Releasing the outer
//    one would take the inner one's backing file with it.
bool FileManager::is_mount_evictable(MountPoint *mp)
{
    FileSystem *fs = mp->get_embedded() ? mp->get_embedded()->getFileSystem() : NULL;
    if (!fs) {
        return false;
    }
    for (int i = 0; i < open_file_list.get_elements(); i++) {
        File *f = open_file_list[i];
        if (f && (f->get_file_system() == fs)) {
            return false;
        }
    }
    for (int i = 0; i < open_directory_fs.get_elements(); i++) {
        if (open_directory_fs[i] == fs) {
            return false;
        }
    }
    for (int i = 0; i < mount_points.get_elements(); i++) {
        MountPoint *other = mount_points[i];
        if (other && (other != mp) && other->get_file() &&
            (other->get_file()->get_file_system() == fs)) {
            return false;
        }
    }
    return true;
}

// Release least-recently-used mounts until the cache is back within its bound.
//
// The cap is deliberately soft: if nothing is evictable we keep every mount
// rather than break one that is in use. Exceeding the bound is a bounded waste;
// freeing a filesystem out from under an open file is corruption.
//
// The mount the user is currently inside is the most recently used one, so
// least-recently-used never selects it. It only becomes a candidate after
// eight other images have been entered, which means navigating away from it.
void FileManager::evict_mount_points(void)
{
    while (mount_points.get_elements() > MOUNT_CACHE_MAX) {
        int victim = -1;
        uint32_t oldest = 0;
        for (int i = 0; i < mount_points.get_elements(); i++) {
            MountPoint *mp = mount_points[i];
            if (!mp || !is_mount_evictable(mp)) {
                continue;
            }
            if ((victim < 0) || (mp->get_last_used() < oldest)) {
                victim = i;
                oldest = mp->get_last_used();
            }
        }
        if (victim < 0) {
            // Everything still in use. Keep them all and try again next time.
            break;
        }
        printf("FileManager: releasing least recently used mount '%s'\n",
               mount_points[victim]->get_path());
        // Unlist before releasing: closing the backing file can delete it, and that walks mount_points.
        MountPoint *victim_mp = mount_points[victim];
        mount_points.remove(victim_mp);
        release_mount_point(victim_mp);
    }
}


// A mounted image holds that image's BAM and directory in memory. A write to
// the image file through any other handle leaves that copy describing an image
// that no longer exists, so the next allocation through the mount hands out
// blocks the other writer has already used. Drop the mount when such a handle
// is opened and again when it is closed; the next access to the image mounts it
// from the file as it now stands.
// Release descendants before their parent; cached children hold backing files
// open too, but only live files/directories should prevent a refresh.
bool FileManager::discard_mount_tree(MountPoint *mp)
{
    mp->mark_stale();
    FileSystem *fs = mp->get_embedded()->getFileSystem();
    for (int i = 0; i < mount_points.get_elements();) {
        MountPoint *child = mount_points[i];
        int count = mount_points.get_elements();
        if (child && child != mp && child->get_file()->get_file_system() == fs) {
            discard_mount_tree(child);
        }
        i = (count == mount_points.get_elements()) ? i + 1 : 0;
    }
    if (!is_mount_evictable(mp)) {
        return false;
    }
    mount_points.remove(mp);
    release_mount_point(mp);
    return true;
}

void FileManager::discard_mounts_of_file(const char *path)
{
    if (!path) {
        return;
    }
    mstring backing_path(path); // Releasing a mount can also close the file owning path.
    for (int i = 0; i < mount_points.get_elements();) {
        MountPoint *mp = mount_points[i];
        int count = mount_points.get_elements();
        if (mp && mp->get_file() && !strcasecmp(mp->get_file()->get_path(), backing_path.c_str())) {
            discard_mount_tree(mp);
        }
        i = (count == mount_points.get_elements()) ? i + 1 : 0;
    }
}

// A file open for writing writes its entry back into the entry's old slot when it closes, so it
// must not be deleted or renamed meanwhile. A mount still held has a file open inside the image.
bool FileManager::in_use_for_writing(const char *path)
{
    discard_mounts_of_file(path);
    for (int i = 0; i < mount_points.get_elements(); i++) {
        MountPoint *mp = mount_points[i];
        if (mp && mp->get_file() && !strcasecmp(mp->get_file()->get_path(), path)) {
            return true; // its handle is open for reading and writing
        }
    }
    for (int i = 0; i < open_file_list.get_elements(); i++) {
        File *f = open_file_list[i];
        if (f && f->write_intent && !strcasecmp(f->get_path(), path)) {
            return true;
        }
    }
    return false;
}

MountPoint *FileManager::add_mount_point(SubPath *path, File *file, FileSystemInFile *emb)
{
    printf("FileManager :: add_mount_point: (FS=%p, path='%s')\n", file->get_file_system(), path->get_path());
    MountPoint *mp = new MountPoint(path, file, emb);
    mount_points.append(mp);
    return mp;
}

MountPoint *FileManager::find_mount_point(SubPath *path, FileInfo *info)
{
    //printf("FileManager :: find_mount_point: '%s' (FS=%p, Path='%s')\n", info->lfname, info->fs, path->get_path());
    lock();
    for (int i = 0; i < mount_points.get_elements(); i++) {
        MountPoint *cached = mount_points[i];
        if (cached->match(info->fs, path)) {
            if (cached->is_stale() && discard_mount_tree(cached)) {
                break;
            }
            cached->touch(++mount_use_seq);
            unlock();
            return cached;
        }
    }

    File *file;
    FileSystemInFile *emb = 0;
    MountPoint *mp = 0;

    uint8_t flags = info->is_writable() ? FA_READ | FA_WRITE : FA_READ;

    FRESULT fr = info->fs->file_open(path->get_path(), flags, &file);
    if (fr == FR_OK) {
        path->get_root_path(file->get_path_reference());
        note_managed_temp_open(file);
        FileInfo embedded_info(*info);
        for (int i = 0; i < open_file_list.get_elements(); i++) {
            File *other = open_file_list[i];
            if (other && other->write_intent && !strcasecmp(other->get_path(), file->get_path())) {
                // Another writer can change the allocation map independently of this filesystem.
                embedded_info.attrib |= AM_RDO;
                break;
            }
        }
        emb = FileSystemInFile::getEmbeddedFileSystemFactory()->create(&embedded_info);
        if (emb) {
            emb->init(file);
            if (emb->getFileSystem()) {
                mp = add_mount_point(path, file, emb);
                mp->touch(++mount_use_seq);
                // Trim after adding, never before: the mount just created is
                // the most recent, so it is never its own victim.
                evict_mount_points();
            }
            else {
                delete emb;
                fclose(file);
            }
        } else {
            fclose(file);
        }
    } else {
        printf("FileManager -> can't open file %s to create mountpoint.%s\n", path->get_path(), FileSystem :: get_error_string(fr));
    }
    unlock();
    return mp;
}


FRESULT FileManager::delete_file_impl(PathInfo &pathInfo)
{
    FRESULT fres = find_pathentry(pathInfo, false);
    if (fres != FR_OK) {
        return fres;
    }
    mstring open_path;
    if (in_use_for_writing(pathInfo.workPath.getTail(0, open_path))) {
        return FR_LOCKED;
    }
    FileSystem *fs = pathInfo.getLastInfo()->fs;
    fres = fs->file_delete(pathInfo.getPathFromLastFS());
    if (fres == FR_OK) {
        mstring work;
        mstring full_path;
        note_managed_temp_deleted(pathInfo.workPath.getTail(0, full_path));
        pathInfo.workPath.getHead(work);
        sendEventToObservers(eNodeRemoved, pathInfo.workPath.getSub(0, pathInfo.index - 1, work),
                pathInfo.getFileName());
    }
// LOCK & UNLOCK
    return fres;
}

FRESULT FileManager::delete_file(const char *pathname)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(pathname);
    lock();
    FRESULT fres = delete_file_impl(pathInfo);
    unlock();
    return fres;
}

// Sets the attribute bits in mask to those in attrib, for the file systems that keep any.
FRESULT FileManager::set_attributes(const char *pathname, uint8_t attrib, uint8_t mask)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(pathname);
    lock();
    FRESULT fres = find_pathentry(pathInfo, false);
    if (fres == FR_OK) {
        fres = pathInfo.getLastInfo()->fs->file_attrib(pathInfo.getPathFromLastFS(), attrib, mask);
        if (fres == FR_OK) {
            mstring work;
            sendEventToObservers(eRefreshDirectory, pathInfo.getFullPath(work, -1), "");
        }
    }
    unlock();
    return fres;
}

// The label the file system itself holds for a directory, where it has one (SI-064).
FRESULT FileManager::set_dir_label(const char *pathname, const char *name, const char *id)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(pathname);
    lock();
    // A mount point is entered, as open_directory() does, so the label of a directory
    // inside a mounted image is the one the command reaches.
    FRESULT fres = find_pathentry(pathInfo, true);
    FileInfo *inf = pathInfo.getLastInfo();
    if ((fres == FR_OK) && (!inf || !inf->fs)) {
        fres = FR_NO_FILESYSTEM; // as get_free() answers the same path
    }
    if (fres == FR_OK) {
        fres = inf->fs->dir_set_label(pathInfo.getPathFromLastFS(), name, id);
        if (fres == FR_OK) {
            mstring work;
            sendEventToObservers(eRefreshDirectory, pathInfo.getFullPath(work, -1), "");
        }
    }
    unlock();
    return fres;
}

// The write lock of the medium the path is on, where the medium records one.
FRESULT FileManager::set_write_lock(const char *pathname, bool locked)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(pathname);
    lock();
    FRESULT fres = find_pathentry(pathInfo, true);
    FileInfo *inf = pathInfo.getLastInfo();
    if ((fres == FR_OK) && (!inf || !inf->fs)) {
        fres = FR_NO_FILESYSTEM;
    }
    if (fres == FR_OK) {
        fres = inf->fs->set_write_lock(locked);
        if (fres == FR_OK) {
            mstring work;
            sendEventToObservers(eRefreshDirectory, pathInfo.getFullPath(work, -1), "");
        }
    }
    unlock();
    return fres;
}

FRESULT FileManager::delete_file(Path *path, const char *name)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path, name);
    lock();
    FRESULT fres = delete_file_impl(pathInfo);
    unlock();
    return fres;
}

FRESULT FileManager::delete_recursive(Path *path, const char *name)
{
    FileInfo *info = new FileInfo(INFO_SIZE); // I do not use the stack here for the whole structure, because
    // we might recurse deeply. Our stack is maybe small.

    FRESULT ret = FR_OK;
    if ((ret = fstat(path, name, *info)) == FR_OK) {
        if (info->is_directory()) {
            path->cd(name);
            IndexedList<FileInfo *> *dirlist = new IndexedList<FileInfo *>(16, NULL);
            // with the hidden files, or the directory would not be empty in the end
            FRESULT get_dir_result = get_directory(path, *dirlist, NULL, true);
            if (get_dir_result == FR_OK) {
                for (int i = 0; i < dirlist->get_elements(); i++) {
                    FileInfo *el = (*dirlist)[i];
                    ret = delete_recursive(path, el->lfname);
                }
            } else {
                ret = get_dir_result;
            }
            delete_directory_list(dirlist);
            path->cd("..");
        }
        // After recursive deletion, the dir should be empty.
        ret = delete_file(path, name);
    }
    printf("Deleting %s%s: %s\n", path->get_path(), name, FileSystem::get_error_string(ret));
    delete info;
    return ret;
}


FRESULT FileManager::rename(Path *path, const char *old_name, const char *new_name)
{
    PathInfo pathInfoFrom(rootfs);
    pathInfoFrom.init(path, old_name);
    PathInfo pathInfoTo(rootfs);
    pathInfoTo.init(path, new_name);
    return rename_impl(pathInfoFrom, pathInfoTo);
}

FRESULT FileManager::rename(Path *old_path, const char *old_name, Path *new_path, const char *new_name)
{
    PathInfo pathInfoFrom(rootfs);
    pathInfoFrom.init(old_path, old_name);
    PathInfo pathInfoTo(rootfs);
    pathInfoTo.init(new_path, new_name);
    return rename_impl(pathInfoFrom, pathInfoTo);
}

FRESULT FileManager::rename(const char *old_name, const char *new_name)
{
    PathInfo pathInfoFrom(rootfs);
    pathInfoFrom.init(old_name);
    PathInfo pathInfoTo(rootfs);
    pathInfoTo.init(new_name);
    return rename_impl(pathInfoFrom, pathInfoTo);
}

FRESULT FileManager::rename_impl(PathInfo &from, PathInfo &to)
{
    lock();
    FRESULT fres = find_pathentry(from, false);
    if (fres != FR_OK) {
        unlock();
        return fres;
    }
    mstring open_path;
    if (in_use_for_writing(from.workPath.getTail(0, open_path))) {
        unlock();
        return FR_LOCKED;
    }

    // source file was found
    fres = find_pathentry(to, false);
    if (fres == FR_NO_PATH) {
        unlock();
        return fres;
    }

    if (fres == FR_NO_FILE) { // we MAY be able to do this..
        if (to.getLastInfo()->fs != from.getLastInfo()->fs) {
            printf("Trying to move a file from one file system to another.\n");
            unlock();
            return FR_INVALID_DRIVE;
        }
        // A directory cannot move inside itself, or its tree would become unreachable. FAT does not
        // check this, and it matches names without regard to case.
        const char *src = from.getPathFromLastFS();
        const char *dst = to.getPathFromLastFS();
        int n = strlen(src);
        while ((n > 0) && (src[n - 1] == '/')) {
            n--;
        }
        if ((n > 0) && !strncasecmp(src, dst, n) && (dst[n] == '/')) {
            unlock();
            return FR_DENIED;
        }
        fres = from.getLastInfo()->fs->file_rename(src, dst);
        if (fres == FR_OK) {
            mstring from_file_path, to_file_path;
            mstring from_dir_path, to_dir_path;
            note_managed_temp_renamed(from.workPath.getTail(0, from_file_path), to.workPath.getTail(0, to_file_path));
            const char *from_path = from.getFullPath(from_dir_path, -1);
            const char *to_path = to.getFullPath(to_dir_path, -1);
            sendEventToObservers(eRefreshDirectory, from_path, "");
            if (strcmp(from_path, to_path) != 0) {
                sendEventToObservers(eRefreshDirectory, to_path, "");
            }
        }
        unlock();
        return fres;
    }
    unlock();

    if (fres == FR_OK)
        return FR_EXIST;
    return fres;
}

FRESULT FileManager::create_dir(const char *pathname)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(pathname);

    lock();
    FRESULT fres = find_pathentry(pathInfo, false);
    if (fres == FR_OK) {
        unlock();
        return FR_EXIST;
    }
    if (fres == FR_OK) {
        unlock();
        return FR_EXIST;
    }
    if (fres == FR_NO_FILE) {
        FileSystem *fs = pathInfo.getLastInfo()->fs;
        fres = fs->dir_create(pathInfo.getPathFromLastFS());
        if (fres == FR_OK) {
            mstring work;
            sendEventToObservers(eNodeAdded, pathInfo.getFullPath(work, -1), pathInfo.getFileName());
        }
    }
    unlock();
    return fres;
}

FRESULT FileManager::create_dir(Path *path, const char *name)
{
    PathInfo pathInfo(rootfs);
    pathInfo.init(path, name);

    lock();
    FRESULT fres = find_pathentry(pathInfo, false);
    if (fres == FR_OK) {
        unlock();
        return FR_EXIST;
    }
    if (fres == FR_OK) {
        unlock();
        return FR_EXIST;
    }
    if (fres == FR_NO_FILE) {
        FileSystem *fs = pathInfo.getLastInfo()->fs;
        fres = fs->dir_create(pathInfo.getPathFromLastFS());
        if (fres == FR_OK) {
            // 'name' may carry a whole path, so the entry that was just
            // created is the one to publish, not the caller's arguments.
            mstring work;
            sendEventToObservers(eNodeAdded, pathInfo.getFullPath(work, -1), pathInfo.getFileName());
        }
    }
    unlock();
    return fres;
}

// Hidden files in a directory are only copied when asked for, as in get_directory().
FRESULT FileManager::fcopy(const char *path, const char *filename, const char *dest, const char *dest_filename, bool overwrite, bool hidden)
{
    printf("Copying %s to %s\n", filename, dest);
    FileInfo *info = new FileInfo(INFO_SIZE); // I do not use the stack here for the whole structure, because
    // we might recurse deeply. Our stack is maybe small.

    Path *sp = get_new_path("copy source");
    sp->cd(path);
    Path *dp = get_new_path("copy destination");
    dp->cd(dest);

    FRESULT ret = FR_OK;
    if ((ret = fstat(sp, filename, *info)) == FR_OK) {
        // In the special case that one tries to copy a file (or dir) onto itself, we just report
        // that we're done.
        if ( sp->equals(dp) && (strcasecmp(info->lfname, dest_filename) == 0)) {
            ret = FR_OK;
        }
        else if (info->attrib & AM_DIR) {
            // create a new directory in our destination path
            FRESULT dir_create_result = create_dir(dp, dest_filename);
            if ((dir_create_result == FR_OK) || (dir_create_result == FR_EXIST)) {
                IndexedList<FileInfo *> *dirlist = new IndexedList<FileInfo *>(16, NULL);
                sp->cd(filename);
                FRESULT get_dir_result = get_directory(sp, *dirlist, NULL, hidden);
                if (get_dir_result == FR_OK) {
                    dp->cd(filename);
                    for (int i = 0; i < dirlist->get_elements(); i++) {
                        FileInfo *el = (*dirlist)[i];
                        ret = fcopy(sp->get_path(), el->lfname, dp->get_path(), el->lfname, overwrite, hidden);
                        if (ret != FR_OK) {
                            break;
                        }
                    }
                }
                else {
                    ret = get_dir_result;
                }
                delete_directory_list(dirlist);
            }
            else {
                ret = dir_create_result;
            }
        }
        else if ((info->attrib & AM_VOL) == 0) { // it is a file!
            File *fi = 0;
            ret = fopen(sp, filename, FA_READ, &fi);
            if (fi) {
                File *fo = 0;
                char dest_name[INFO_SIZE + 4];
                strncpy(dest_name, dest_filename, INFO_SIZE);
                dest_name[INFO_SIZE - 1] = 0;
                // The name of a file in a disk or tape image does not say its type, so that is added here. The name
                // of any other file is complete; its extension may be longer than the three characters of the field.
                if (info->name_format & (NAME_FORMAT_CBM | NAME_FORMAT_NOTYPE)) {
                    ensure_extension(dest_name, info->extension, sizeof(dest_name));
                }
                uint8_t writeflags = (overwrite)? (FA_WRITE|FA_CREATE_ALWAYS) : (FA_WRITE|FA_CREATE_NEW);
                ret = fopen(dp, dest_name, writeflags, &fo);
                if (fo) {
                    uint8_t *buffer = new uint8_t[32768];
                    uint32_t transferred, written;
                    do {
                        FRESULT frd_result = fi->read(buffer, 32768, &transferred);
#if OS
                        vTaskDelay(2); // since this might take long, we should give other tasks chance to poll the USB devices
#endif
                        if (frd_result == FR_OK) {
                            FRESULT fwr_result = fo->write(buffer, transferred, &written);
#if OS
                            vTaskDelay(2); // since this might take long, we should give other tasks chance to poll the USB devices
#endif
                            if (fwr_result != FR_OK) {
                                ret = fwr_result;
                                break;
                            }
                        }
                        else {
                            ret = frd_result;
                            break;
                        }
                    } while (transferred > 0);

                    delete[] buffer;
                    fclose(fo);
                    fclose(fi);
                }
                else { // no output file
                    printf("Cannot open output file %s\n", filename);
                    fclose(fi);
                }
            }
            else {
                printf("Cannot open input file %s\n", filename);
            }
        } // is file?
    }
    else {
        printf("Could not stat %s (%s)\n", filename, FileSystem::get_error_string(ret));
    }
    release_path(sp);
    release_path(dp);
    delete info;
    return ret;
}

FRESULT FileManager :: load_file(const char *path, const char *filename, uint8_t *mem, uint32_t maxlen, uint32_t *transferred)
{
    if (strlen(filename) == 0) {
        return FR_NO_FILE;
    }
    File *file = 0;
    FRESULT fres = fopen(path, filename, FA_READ, &file);
    uint32_t tr = 0;
    if (fres == FR_OK) {
        fres = file->read(mem, maxlen, &tr);
        fclose(file);
    }
    if (transferred) {
        *transferred = tr;
    }
    return fres;
}

FRESULT FileManager :: save_file(bool overwrite, const char *path, const char *filename, const uint8_t *mem, uint32_t len, uint32_t *transferred)
{
    File *file = 0;
    uint8_t flag = FA_WRITE | (overwrite ? FA_CREATE_ALWAYS : FA_CREATE_NEW);
    FRESULT fres = fopen(path, filename, flag, &file);
    uint32_t tr = 0;
    if (fres == FR_OK) {
        fres = file->write(mem, len, &tr);
        fclose(file);
    }
    if (transferred) {
        *transferred = tr;
    }
    return fres;
}

const char *FileManager::eventStrings[] = {
        "eRefreshDirectory",  // Contents of directory have changed
        "eNodeAdded",         // New Node
        "eNodeRemoved",       // Node no longer exists (deleted)
        "eNodeMediaRemoved",  // Node lost all its children
        "eNodeUpdated",       // Node status changed (= redraw line)
        "eChangeDirectory",   // Request to change current directory within observer task
        };
