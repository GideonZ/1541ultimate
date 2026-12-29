// Deleting a folder also deletes the hidden files in it, which a listing leaves out (issue #261), so moving
// a folder to another drive, which is a copy and a delete, has to copy them (issue #1302).

#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

#include "filemanager.h"
#include "macros.h"
#include "filesystem_fat.h"

static const char *testname = "Suite14-DeleteHiddenFiles";

static void put_file(FileManager *fm, const char *name, const char *text)
{
    File *f = NULL;
    uint32_t tr = 0;
    REQUIRE(fm->fopen(name, FA_WRITE | FA_CREATE_NEW, &f) == FR_OK);
    REQUIRE(f->write(text, strlen(text), &tr) == FR_OK);
    fm->fclose(f);
}

static bool has_file(FileManager *fm, const char *name, const char *text)
{
    File *f = NULL;
    char buffer[32];
    uint32_t tr = 0;
    if (fm->fopen(name, FA_READ, &f) != FR_OK) {
        return false;
    }
    FRESULT res = f->read(buffer, sizeof(buffer), &tr);
    fm->fclose(f);
    return (res == FR_OK) && (tr == strlen(text)) && !memcmp(buffer, text, tr);
}

// The same calls as "Move to..." in the file browser makes for another drive.
static void move_with_hidden_files(FileManager *fm)
{
    static const char *names[] = { "Game.prg", ".hid", "desktop.ini", "sub/.dot", ".Trashes/501" };
    char name[64];
    REQUIRE(fm->create_dir("/Fat/mv") == FR_OK);
    REQUIRE(fm->create_dir("/Fat/mv/sub") == FR_OK);
    REQUIRE(fm->create_dir("/Fat/mv/.Trashes") == FR_OK);
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        sprintf(name, "/Fat/mv/%s", names[i]);
        put_file(fm, name, names[i]);
    }
    REQUIRE(fm->set_attributes("/Fat/mv/desktop.ini", AM_HID | AM_SYS, AM_HID | AM_SYS) == FR_OK);

    // A copy leaves them out, as before.
    REQUIRE(fm->create_dir("/Temp/copied") == FR_OK);
    REQUIRE(fm->fcopy("/Fat", "mv", "/Temp/copied", "mv", false) == FR_OK);
    REQUIRE(has_file(fm, "/Temp/copied/mv/Game.prg", "Game.prg"));
    REQUIRE(!has_file(fm, "/Temp/copied/mv/.hid", ".hid"));
    REQUIRE(!has_file(fm, "/Temp/copied/mv/desktop.ini", "desktop.ini"));

    Path *src = fm->get_new_path("movehidden");
    Path *dst = fm->get_new_path("movehidden");
    src->cd("/Fat");
    dst->cd("/Temp");
    REQUIRE(fm->rename(src, "mv", dst, "mv") == FR_INVALID_DRIVE);
    REQUIRE(fm->fcopy("/Fat", "mv", "/Temp", "mv", false, true) == FR_OK);
    REQUIRE(fm->delete_recursive(src, "mv") == FR_OK);
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        sprintf(name, "/Temp/mv/%s", names[i]);
        REQUIRE(has_file(fm, name, names[i]));
    }
    FileInfo info(INFO_SIZE);
    REQUIRE(fm->fstat("/Fat/mv", info) != FR_OK);

    REQUIRE(fm->delete_recursive(dst, "mv") == FR_OK);
    REQUIRE(fm->delete_recursive(dst, "copied") == FR_OK);
    fm->release_path(src);
    fm->release_path(dst);
}

void execute_suite14(FileManager *fm)
{
    static const char *dirs[] = {
        "/Fat/mac", "/Fat/mac/.Trashes", "/Fat/mac/.Trashes/501", "/Fat/mac/Games", "/Fat/keep"
    };
    static const char *files[] = {
        "/Fat/mac/.DS_Store", "/Fat/mac/._Game.prg", "/Fat/mac/Game.prg", "/Fat/mac/..odd",
        "/Fat/mac/.Trashes/501/.deep", "/Fat/mac/Games/desktop.ini", "/Fat/keep/.hidden"
    };
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        REQUIRE(fm->create_dir(dirs[i]) == FR_OK);
    }
    for (unsigned i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        File *f = NULL;
        REQUIRE(fm->fopen(files[i], FA_WRITE | FA_CREATE_NEW, &f) == FR_OK);
        fm->fclose(f);
    }
    REQUIRE(fm->set_attributes("/Fat/mac/Games/desktop.ini", AM_HID | AM_SYS, AM_HID | AM_SYS) == FR_OK);

    Path *p = fm->get_new_path("deletehidden");
    p->cd("/Fat");
    FRESULT res = fm->delete_recursive(p, "mac");
    printf("%s: delete: %s\n", testname, FileSystem::get_error_string(res));
    REQUIRE(res == FR_OK);
    REQUIRE(!strcmp(p->get_path(), "/Fat/"));
    FileInfo info(INFO_SIZE);
    REQUIRE(fm->fstat("/Fat/mac", info) != FR_OK);
    REQUIRE(fm->fstat("/Fat/keep/.hidden", info) == FR_OK); // nothing beside it has gone

    // A listing still leaves them out.
    IndexedList<FileInfo *> list(4, NULL);
    p->cd("keep");
    REQUIRE(fm->get_directory(p, list, NULL) == FR_OK);
    REQUIRE(list.get_elements() == 0);
    p->cd("..");
    REQUIRE(fm->delete_recursive(p, "keep") == FR_OK);
    fm->release_path(p);
    move_with_hidden_files(fm);
    printf("[%s] passed\n", testname);
}
