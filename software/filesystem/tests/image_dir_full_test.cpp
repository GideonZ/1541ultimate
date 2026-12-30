// create() looks for a free entry in the first 256 only. When there is none it
// is refused; it must not take over an entry that is in use. The real
// FileManager, FileSystemFAT and FileSystemCBM on a RAM block device.
#include "../../io/usb/tests/host_test/host_test.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "../../filemanager/file_device.h"
#include "../../filemanager/filemanager.h"
#include "../blockdev_ram.h"
#include "../filesystem_fat.h"
#include "../embedded_d64.h"

extern "C" void dump_hex_relative(const void *, int) { }

// Only asked in a build with the DOS worker.
bool uci_worker_abort_asked(void) { return false; }

namespace {

const int SECTOR = 512;
const int SECTORS = 16384;

FileManager *fm() { return FileManager::getFileManager(); }

// A FAT medium as /Usb0, for as long as this lives.
struct Usb {
    std::vector<uint8_t> memory;
    BlockDevice_Ram blk;
    FileDevice *dev;
    Usb() : memory((size_t)SECTOR * SECTORS, 0), blk(&memory[0], SECTOR, SECTORS)
    {
        Partition prt(&blk, 0, SECTORS, 1);
        FileSystemFAT *fs = new FileSystemFAT(&prt);
        FRESULT res = fs->format("TEST");
        delete fs;
        if (res != FR_OK) {
            throw host_test::TestFailure("format of the RAM medium failed");
        }
        dev = new FileDevice(&blk, "Usb0", "Usb0");
        dev->setFloppy();
        fm()->add_root_entry(dev);
        dev->attach_disk(SECTOR);
        dev->probe();
    }
    ~Usb()
    {
        fm()->remove_root_entry(dev);
        dev->detach_disk();
        delete dev;
    }
};

FRESULT write_file(const char *name, int size, uint8_t flags = FA_WRITE | FA_CREATE_NEW)
{
    File *f = NULL;
    FRESULT res = fm()->fopen(name, flags, &f);
    if (res != FR_OK) {
        return res;
    }
    std::vector<uint8_t> data(size + 1, 0x44);
    uint32_t n = 0;
    res = f->write(&data[0], size, &n);
    fm()->fclose(f);
    return res;
}

// An empty disk image: mode as in FileSystemInFile_D64.
void make_image(const char *name, int bytes, int mode)
{
    ASSERT_EQ(write_file(name, bytes), FR_OK);
    File *f = NULL;
    ASSERT_EQ(fm()->fopen(name, FA_READ | FA_WRITE, &f), FR_OK);
    FileSystemInFile_D64 *image = new FileSystemInFile_D64(mode, true);
    image->init(f);
    image->getFileSystem()->format("TEST,AA");
    image->getFileSystem()->sync();
    delete image;
    fm()->fclose(f);
}

// "name:size " for every entry
std::string listing(const char *dir)
{
    Path *p = fm()->get_new_path("test");
    p->cd(dir);
    IndexedList<FileInfo *> list(16, NULL);
    fm()->get_directory(p, list, NULL);
    std::string out;
    for (int i = 0; i < list.get_elements(); i++) {
        char name[80];
        if (!(list[i]->attrib & AM_VOL)) {
            out += list[i]->generate_fat_name(name, sizeof(name));
            out += ":" + std::to_string(list[i]->size) + " ";
        }
        delete list[i];
    }
    fm()->release_path(p);
    return out;
}

std::string name_in(const std::string &dir, int i)
{
    return dir + "/n" + std::to_string(i) + ".prg";
}

void fill(const std::string &dir, int count)
{
    for (int i = 0; i < count; i++) {
        ASSERT_EQ(write_file(name_in(dir, i).c_str(), 100), FR_OK);
    }
}

} // namespace

TEST(ImageDirFull, TheLastEntryIsStillGiven)
{
    Usb usb;
    make_image("/Usb0/img.d81", 819200, 2);
    fill("/Usb0/img.d81", 255);
    std::string before = listing("/Usb0/img.d81");
    EXPECT_EQ(write_file("/Usb0/img.d81/last.prg", 100), FR_OK);
    EXPECT_EQ(listing("/Usb0/img.d81").compare(0, before.size(), before), 0);
    EXPECT_NE(listing("/Usb0/img.d81"), before);
}

TEST(ImageDirFull, AFileIsRefusedAndNoEntryChanges)
{
    Usb usb;
    make_image("/Usb0/img.d81", 819200, 2);
    fill("/Usb0/img.d81", 256);
    std::string before = listing("/Usb0/img.d81");
    File *f = NULL;
    EXPECT_EQ(fm()->fopen("/Usb0/img.d81/more.prg", FA_WRITE | FA_CREATE_NEW, &f), FR_DISK_FULL);
    if (f) {
        fm()->fclose(f);
    }
    EXPECT_EQ(listing("/Usb0/img.d81"), before);
    // a file that is there can still be replaced
    EXPECT_EQ(write_file(name_in("/Usb0/img.d81", 7).c_str(), 100, FA_WRITE | FA_CREATE_ALWAYS), FR_OK);
    EXPECT_EQ(listing("/Usb0/img.d81"), before);
}

TEST(ImageDirFull, ACopyIntoItReportsItAndDeletesNothing)
{
    Usb usb;
    make_image("/Usb0/img.d81", 819200, 2);
    fill("/Usb0/img.d81", 256);
    ASSERT_EQ(write_file("/Usb0/source.prg", 3000), FR_OK);
    std::string before = listing("/Usb0/img.d81");
    EXPECT_EQ(fm()->fcopy("/Usb0", "source.prg", "/Usb0/img.d81", "copy.prg", false), FR_DISK_FULL);
    EXPECT_EQ(listing("/Usb0/img.d81"), before);
}

TEST(ImageDirFull, ADirectoryIsRefused)
{
    Usb usb;
    make_image("/Usb0/img.dnp", 4 * 65536, 3);
    fill("/Usb0/img.dnp", 256);
    std::string before = listing("/Usb0/img.dnp");
    EXPECT_EQ(fm()->create_dir("/Usb0/img.dnp/sub"), FR_DISK_FULL);
    EXPECT_EQ(listing("/Usb0/img.dnp"), before);
}
