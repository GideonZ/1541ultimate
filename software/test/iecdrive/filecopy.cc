// Copying a file keeps its whole name (issue #652). Only a file whose type is not part of its
// name, as in a disk or tape image, gets the type added as an extension.

#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>

#include "filemanager.h"
#include "macros.h"
#include "embedded_d64.h"

static void put(const char *testname, FileManager *fm, const char *path, const uint8_t *data, int len)
{
    File *f = NULL;
    uint32_t tr = 0;
    REQUIRE(fm->fopen(path, FA_WRITE | FA_CREATE_ALWAYS, &f) == FR_OK);
    REQUIRE((f->write(data, len, &tr) == FR_OK) && ((int)tr == len));
    fm->fclose(f);
}

// The name exactly as the directory holds it, as a lookup ignores the case.
static bool listed(FileManager *fm, const char *dir, const char *name)
{
    Path *p = fm->get_new_path("filecopy");
    p->cd(dir);
    IndexedList<FileInfo *> list(16, NULL);
    fm->get_directory(p, list, NULL);
    bool found = false;
    for (int i = 0; i < list.get_elements(); i++) {
        found = found || !strcmp(list[i]->lfname, name);
        delete list[i];
    }
    fm->release_path(p);
    return found;
}

static void check_byte(const char *testname, FileManager *fm, const char *path, uint8_t value)
{
    File *f = NULL;
    uint8_t byte = 0;
    uint32_t tr = 0;
    REQUIRE(fm->fopen(path, FA_READ, &f) == FR_OK);
    REQUIRE((f->read(&byte, 1, &tr) == FR_OK) && (tr == 1) && (byte == value));
    fm->fclose(f);
}

void execute_suite13(FileManager *fm)
{
    const char *testname = "Suite13-FileCopyNames";
    REQUIRE(fm->create_dir("/Fat/cpfrom") == FR_OK);
    REQUIRE(fm->create_dir("/Fat/cpfrom/sub.folder") == FR_OK);
    REQUIRE(fm->create_dir("/Fat/cpto") == FR_OK);

    // The two names of the issue, which both became foo.bar, and others that lost something.
    static const char *names[] = {
        "foo.bar1234", "foo.bar5678", "photo.jpeg", "GAME.PRG", "V1.PRG2", "noext", "a.b.c.config", "x.c",
        "sub.folder/deep.html",
        "a name of more than a hundred characters, which is still one that a FAT medium and the browser can hold.text",
    };
    const int count = sizeof(names) / sizeof(names[0]);
    char path[200];
    for (int i = 0; i < count; i++) {
        uint8_t byte = (uint8_t)(i + 1);
        sprintf(path, "/Fat/cpfrom/%s", names[i]);
        put(testname, fm, path, &byte, 1);
    }
    for (int i = 0; i < count; i++) {
        if (!strchr(names[i], '/')) {
            FRESULT res = fm->fcopy("/Fat/cpfrom", names[i], "/Fat/cpto", names[i], false);
            printf("%s: %s: %s, name kept: %d\n", testname, names[i], FileSystem::get_error_string(res),
                   listed(fm, "/Fat/cpto", names[i]));
            REQUIRE(res == FR_OK);
            REQUIRE(listed(fm, "/Fat/cpto", names[i]));
        }
    }
    REQUIRE(fm->fcopy("/Fat/cpfrom", "sub.folder", "/Fat/cpto", "sub.folder", false) == FR_OK);
    for (int i = 0; i < count; i++) {
        sprintf(path, "/Fat/cpto/%s", names[i]);
        check_byte(testname, fm, path, (uint8_t)(i + 1));
    }
    REQUIRE(fm->fcopy("/Fat/cpfrom", "foo.bar1234", "/Fat/cpto", "foo.bar1234", false) == FR_EXIST);
    REQUIRE(fm->fcopy("/Fat/cpfrom", "foo.bar1234", "/Fat/cpto", "foo.bar1234", true) == FR_OK);

    // Programs in a tape image. The type is not in the name, also when that looks like it.
    static const char *taped[][2] = {
        { "V1.2", "V1.2.prg" }, { "V1.PRG2", "V1.PRG2.prg" }, { "PLAIN", "PLAIN.prg" }, { "V1.PRG", "V1.PRG" },
    };
    REQUIRE(fm->create_dir("/Fat/cptape") == FR_OK);
    for (int i = 0; i < 4; i++) {
        uint8_t t64[64 + 32 + 3];
        memset(t64, 0, sizeof(t64));
        strcpy((char *)t64, "C64S tape image file");
        t64[0x21] = 1; // version
        t64[0x22] = 1; // one entry, which is used
        t64[0x24] = 1;
        memset(t64 + 0x28, ' ', 24);
        t64[0x40] = 1;
        t64[0x41] = 0x82;
        t64[0x42] = 0x01; // from $0801 to $0804
        t64[0x43] = 0x08;
        t64[0x44] = 0x04;
        t64[0x45] = 0x08;
        t64[0x48] = 64 + 32;
        memset(t64 + 0x50, ' ', 16);
        memcpy(t64 + 0x50, taped[i][0], strlen(taped[i][0]));
        sprintf(path, "/Fat/cpfrom/tape%d.t64", i);
        put(testname, fm, path, t64, sizeof(t64));
        FRESULT res = fm->fcopy(path, taped[i][0], "/Fat/cptape", taped[i][0], false);
        printf("%s: tape %s: %s, as %s: %d\n", testname, taped[i][0], FileSystem::get_error_string(res), taped[i][1],
               listed(fm, "/Fat/cptape", taped[i][1]));
        REQUIRE(res == FR_OK);
        REQUIRE(listed(fm, "/Fat/cptape", taped[i][1]));
    }

    // A disk image: the browser gives the name with the type, which is not added twice.
    static uint8_t blank[174848];
    put(testname, fm, "/Fat/cpfrom/disk.d64", blank, sizeof(blank));
    File *f = NULL;
    REQUIRE(fm->fopen("/Fat/cpfrom/disk.d64", FA_READ | FA_WRITE, &f) == FR_OK);
    {
        FileSystemInFile_D64 emb(0, true);
        emb.init(f);
        REQUIRE(emb.getFileSystem() != NULL);
        REQUIRE(emb.getFileSystem()->format("COPY") == FR_OK);
        REQUIRE(emb.getFileSystem()->sync() == FR_OK);
    }
    fm->fclose(f);
    uint8_t byte = 77;
    put(testname, fm, "/Fat/cpfrom/disk.d64/V3.4.seq", &byte, 1);
    REQUIRE(fm->fcopy("/Fat/cpfrom/disk.d64", "V3.4.seq", "/Fat/cpto", "V3.4.seq", false) == FR_OK);
    check_byte(testname, fm, "/Fat/cpto/V3.4.seq", 77);
    REQUIRE(!listed(fm, "/Fat/cpto", "V3.4.seq.seq"));
    put(testname, fm, "/Fat/cpfrom/disk.d64/V5.PRG2.prg", &byte, 1);
    REQUIRE(fm->fcopy("/Fat/cpfrom/disk.d64", "V5.PRG2.prg", "/Fat/cpto", "V5.PRG2.prg", false) == FR_OK);
    REQUIRE(listed(fm, "/Fat/cpto", "V5.PRG2.prg"));
    // A file gets the name that is asked for, also without the extension of the source.
    REQUIRE(fm->fcopy("/Fat/cpfrom", "photo.jpeg", "/Fat/cpto", "picture", false) == FR_OK);
    REQUIRE(listed(fm, "/Fat/cpto", "picture"));
    // And into one.
    REQUIRE(fm->fcopy("/Fat/cpfrom", "GAME.PRG", "/Fat/cpfrom/disk.d64", "GAME.PRG", false) == FR_OK);
    REQUIRE(listed(fm, "/Fat/cpfrom/disk.d64", "GAME"));
    REQUIRE(fm->fcopy("/Fat/cpfrom", "photo.jpeg", "/Fat/cpfrom/disk.d64", "photo.jpeg", false) == FR_OK);
    fm->print_directory("/Fat/cpfrom/disk.d64");

    Path *p = fm->get_new_path("filecopy");
    p->cd("/Fat");
    fm->delete_recursive(p, "cpfrom");
    fm->delete_recursive(p, "cpto");
    fm->delete_recursive(p, "cptape");
    fm->release_path(p);
    printf("[%s] passed\n", testname);
}
