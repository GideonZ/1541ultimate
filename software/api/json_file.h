#ifndef JSON_FILE_H
#define JSON_FILE_H

#include "filemanager.h"
#include "json.h"

// The version of the JSON files the device writes. Version 1 was written without
// escapes and read without decoding them. A file without a version counts as 1.
#define JSON_FILE_VERSION 2

static inline JSON_Object *parse_json_object(const char *text, uint32_t size, size_t max_tokens, int flags)
{
    char *copy = new char[size + 1]; // the parser writes into it
    memcpy(copy, text, size);
    copy[size] = 0;
    JSON *root = NULL;
    convert_text_to_json_objects(copy, size, max_tokens, &root, flags);
    delete[] copy;
    if (root && (root->type() != eObject)) {
        delete root;
        root = NULL;
    }
    return (JSON_Object *)root;
}

// Reads a JSON file on the device. Returns an error if reading fails. `root` is NULL
// if the file is too large, or not a JSON object. A file of version 1 is read as it
// always was; a later one has to be valid.
static inline FRESULT read_json_file(File *f, size_t max_tokens, JSON_Object **root)
{
    *root = NULL;
    uint32_t size = f->get_size();
    if ((size > 12288) || (size < 2)) {
        return FR_OK;
    }
    char *text = new char[size];
    uint32_t transferred = 0;
    FRESULT fres = f->read(text, size, &transferred);
    if ((fres == FR_OK) && (transferred != size)) {
        fres = FR_DISK_ERR;
    }
    if (fres == FR_OK) {
        *root = parse_json_object(text, size, max_tokens, JSON_RAW_STRINGS);
        if (*root && ((*root)->int_or("version", 1) > 1)) {
            delete *root;
            *root = parse_json_object(text, size, max_tokens, JSON_VALID_ONLY);
        }
    }
    delete[] text;
    return fres;
}

// To be called before a JSON file is overwritten; it must not be if this returns an
// error. A file that is there but not usable lists things the device did not load, so
// it is kept as <name>.bad, or as .bad2 to .bad9 if there is one already.
static inline FRESULT keep_unreadable_json_file(const char *path, const char *name, size_t max_tokens)
{
    FileManager *fm = FileManager :: getFileManager();
    File *f;
    FRESULT fres = fm->fopen(path, name, FA_READ, &f);
    if ((fres == FR_NO_FILE) || (fres == FR_NO_PATH)) {
        return FR_OK; // nothing to keep
    }
    if (fres != FR_OK) {
        return fres;
    }
    JSON_Object *root;
    fres = read_json_file(f, max_tokens, &root);
    bool keep = !root && (f->get_size() > 0);
    delete root;
    fm->fclose(f);
    if ((fres != FR_OK) || !keep) {
        return fres;
    }
    mstring from(path);
    from += "/";
    from += name;
    fres = FR_EXIST;
    for (char n = '1'; (n <= '9') && (fres == FR_EXIST); n++) {
        mstring to(from.c_str());
        to += ".bad";
        if (n > '1') {
            to += n;
        }
        fres = fm->rename(from.c_str(), to.c_str());
    }
    return fres;
}

#endif
