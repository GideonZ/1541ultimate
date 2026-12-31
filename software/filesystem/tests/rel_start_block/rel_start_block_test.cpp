// A relative file in a disk image that never got a data block (only the two
// bytes of its header, or no free block) has 0/0 as its start in the directory,
// and deleting it frees nothing. The real FileManager, FileSystemFAT and
// FileSystemCBM on a RAM block device.
#include "../../../io/usb/tests/host_test/host_test.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "../../../filemanager/file_device.h"
#include "../../../filemanager/filemanager.h"
#include "../../blockdev_ram.h"
#include "../../filesystem_fat.h"
#include "../../embedded_d64.h"

extern "C" void dump_hex_relative(const void *, int) { }

// Only asked in a build with the DOS worker.
bool uci_worker_abort_asked(void) { return false; }

namespace {

const int SECTOR = 512;
const int SECTORS = 16384;
const int OTHERS = 4;
const int OTHER_BYTES = 5080;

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

std::vector<uint8_t> pattern(int size, int seed)
{
    std::vector<uint8_t> v(size);
    for (int i = 0; i < size; i++) {
        v[i] = (uint8_t)(i * 7 + (i >> 8) * 13 + seed);
    }
    return v;
}

// What the write returned; the file is closed either way.
FRESULT write_file(const std::string &name, const std::vector<uint8_t> &data)
{
    File *f = NULL;
    FRESULT res = fm()->fopen(name.c_str(), FA_WRITE | FA_CREATE_NEW, &f);
    if (res != FR_OK) {
        return res;
    }
    uint32_t n = 0;
    res = f->write(&data[0], data.size(), &n);
    fm()->fclose(f);
    return res;
}

std::vector<uint8_t> read_file(const std::string &name, int most)
{
    std::vector<uint8_t> data(most);
    File *f = NULL;
    uint32_t n = 0;
    if (fm()->fopen(name.c_str(), FA_READ, &f) == FR_OK) {
        f->read(&data[0], most, &n);
        fm()->fclose(f);
    }
    data.resize(n);
    return data;
}

uint32_t free_blocks(const char *dir)
{
    Path *p = fm()->get_new_path("test");
    p->cd(dir);
    uint32_t blocks = 0, size = 0;
    fm()->get_free(p, blocks, size);
    fm()->release_path(p);
    return blocks;
}

bool listed(const std::string &name)
{
    FileInfo info(128);
    return fm()->fstat(name.c_str(), info) == FR_OK;
}

// An empty image with a few files in it: mode as in FileSystemInFile_D64.
struct Image {
    std::string path;
    int bytes;
    Image(const char *name, int bytes, int mode) : path(name), bytes(bytes)
    {
        // zeros: what format() leaves alone must not read as an old DOS version
        std::vector<uint8_t> zeros(bytes, 0);
        EXPECT_EQ(write_file(path, zeros), FR_OK);
        File *f = NULL;
        EXPECT_EQ(fm()->fopen(name, FA_READ | FA_WRITE, &f), FR_OK);
        FileSystemInFile_D64 *image = new FileSystemInFile_D64(mode, true);
        image->init(f);
        image->getFileSystem()->format("TEST,AA");
        image->getFileSystem()->sync();
        delete image;
        fm()->fclose(f);
        for (int i = 0; i < OTHERS; i++) {
            EXPECT_EQ(write_file(other(i), pattern(OTHER_BYTES, i)), FR_OK);
        }
    }
    std::string other(int i) const { return path + "/f" + std::to_string(i) + ".prg"; }
    void fill() const
    {
        EXPECT_EQ(write_file(path + "/fill.prg", std::vector<uint8_t>(bytes, 1)), FR_DISK_FULL);
        EXPECT_EQ(free_blocks(path.c_str()), 0u);
    }
    bool others_intact() const
    {
        for (int i = 0; i < OTHERS; i++) {
            if (read_file(other(i), OTHER_BYTES + 1000) != pattern(OTHER_BYTES, i)) {
                return false;
            }
        }
        return true;
    }
    // track * 256 + sector of the start of the relative file 'name' (upper
    // case), from the directory entry itself; -1 if there is no such entry.
    int start_of(const char *name) const
    {
        std::vector<uint8_t> image = read_file(path, bytes);
        std::string padded(name);
        padded.resize(16, (char)0xA0);
        for (size_t at = 0; at + 32 <= image.size(); at += 32) {
            const uint8_t *e = &image[at];
            if (((e[2] & 0x0F) == 4) && !memcmp(e + 5, padded.data(), 16)) {
                return e[3] * 256 + e[4];
            }
        }
        return -1;
    }
};

// Two bytes are the header of a relative file: no data block yet.
void two_bytes(const char *name, int bytes, int mode)
{
    Usb usb;
    Image image(name, bytes, mode);
    uint32_t before = free_blocks(name);
    EXPECT_EQ(write_file(image.path + "/two.rel", std::vector<uint8_t>(2, 0x44)), FR_OK);
    EXPECT_EQ(image.start_of("TWO"), 0);
    EXPECT_EQ(free_blocks(name), before);
}

void no_free_block(const char *name, int bytes, int mode)
{
    Usb usb;
    Image image(name, bytes, mode);
    image.fill();
    EXPECT_EQ(write_file(image.path + "/full.rel", std::vector<uint8_t>(3000, 0x44)), FR_DISK_FULL);
    EXPECT_EQ(image.start_of("FULL"), 0);
}

} // namespace

TEST(RelStartBlock, TwoBytesInAD64) { two_bytes("/Usb0/img.d64", 174848, 0); }
TEST(RelStartBlock, TwoBytesInAD81) { two_bytes("/Usb0/img.d81", 819200, 2); }
TEST(RelStartBlock, NoFreeBlockInAD64) { no_free_block("/Usb0/img.d64", 174848, 0); }
TEST(RelStartBlock, NoFreeBlockInAD81) { no_free_block("/Usb0/img.d81", 819200, 2); }

TEST(RelStartBlock, SuchAFileIsListedAndReopened)
{
    Usb usb;
    Image image("/Usb0/img.d81", 819200, 2);
    EXPECT_EQ(write_file("/Usb0/img.d81/two.rel", std::vector<uint8_t>(2, 0x44)), FR_OK);
    EXPECT_TRUE(listed("/Usb0/img.d81/two.rel"));
    // no more than the header can be read
    std::vector<uint8_t> data = read_file("/Usb0/img.d81/two.rel", 100);
    EXPECT_TRUE(data.size() <= 2);
    EXPECT_EQ(image.start_of("TWO"), 0);
    EXPECT_TRUE(image.others_intact());
}

TEST(RelStartBlock, DeletingSuchAFileFreesNothing)
{
    Usb usb;
    Image image("/Usb0/img.d81", 819200, 2);
    uint32_t before = free_blocks("/Usb0/img.d81");
    EXPECT_EQ(write_file("/Usb0/img.d81/two.rel", std::vector<uint8_t>(2, 0x44)), FR_OK);
    EXPECT_EQ(fm()->delete_file("/Usb0/img.d81/two.rel"), FR_OK);
    EXPECT_TRUE(!listed("/Usb0/img.d81/two.rel"));
    EXPECT_EQ(free_blocks("/Usb0/img.d81"), before);
    EXPECT_EQ(write_file("/Usb0/img.d81/later.prg", std::vector<uint8_t>(20000, 0xEE)), FR_OK);
    EXPECT_TRUE(image.others_intact());
}
