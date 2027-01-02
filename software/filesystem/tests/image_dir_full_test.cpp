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

// Filling an image up: every block that the allocation map offers is handed out,
// none twice, and the map on the image is the one its files account for. The map
// and the chains are read here from the bytes of the image file, not through
// FileSystemCBM.
namespace {

enum Kind { D64, D71, D81, DNP };

struct ImageBytes {
    Kind kind;
    std::vector<uint8_t> bytes;

    int tracks() const
    {
        return kind == D64 ? 35 : kind == D71 ? 70 : kind == D81 ? 80 : (int)(bytes.size() >> 16);
    }
    int sectors(int track) const
    {
        if (kind == D81) return 40;
        if (kind == DNP) return 256;
        int t = track > 35 ? track - 35 : track;
        return t <= 17 ? 21 : t <= 24 ? 19 : t <= 30 ? 18 : 17;
    }
    const uint8_t *block(int track, int sector) const
    {
        int abs = sector;
        for (int t = 1; t < track; t++) {
            abs += sectors(t);
        }
        return &bytes[(size_t)abs * 256];
    }
    // is the block free in the image's allocation map
    bool map_free(int track, int sector) const
    {
        switch (kind) {
        case D64:
            return (block(18, 0)[4 * track + 1 + sector / 8] >> (sector % 8)) & 1;
        case D71:
            if (track <= 35) {
                return (block(18, 0)[4 * track + 1 + sector / 8] >> (sector % 8)) & 1;
            }
            return (block(53, 0)[3 * (track - 36) + sector / 8] >> (sector % 8)) & 1;
        case D81:
            return (block(40, track <= 40 ? 1 : 2)[0x10 + 6 * ((track - 1) % 40) + 1 + sector / 8] >> (sector % 8)) & 1;
        default: // 32 bytes for each track from the second block of the map on, the first sector in bit 7
            return (block(1, 2)[32 * track + sector / 8] >> (7 - sector % 8)) & 1;
        }
    }
    // the free count the map keeps for the track; DNP keeps none
    int map_count(int track) const
    {
        switch (kind) {
        case D64: return block(18, 0)[4 * track];
        case D71: return track <= 35 ? block(18, 0)[4 * track] : block(18, 0)[0xDD + track - 36];
        case D81: return block(40, track <= 40 ? 1 : 2)[0x10 + 6 * ((track - 1) % 40)];
        default: return -1;
        }
    }
};

std::vector<uint8_t> content(int file, size_t size)
{
    std::vector<uint8_t> data(size);
    for (size_t i = 0; i < size; i++) {
        data[i] = (uint8_t)(i * 7 + (i >> 8) + file * 31);
    }
    return data;
}

std::vector<uint8_t> read_file(const std::string &name, size_t most)
{
    std::vector<uint8_t> data(most + 1);
    File *f = NULL;
    ASSERT_EQ(fm()->fopen(name.c_str(), FA_READ, &f), FR_OK);
    uint32_t n = 0;
    FRESULT res = f->read(&data[0], data.size(), &n);
    fm()->fclose(f);
    ASSERT_EQ(res, FR_OK);
    data.resize(n);
    return data;
}

void fill_with_data(Kind kind, int bytes, int mode, size_t file_size)
{
    static const char *names[] = { "/Usb0/img.d64", "/Usb0/img.d71", "/Usb0/img.d81", "/Usb0/img.dnp" };
    const std::string image = names[kind];
    Usb usb;
    make_image(image.c_str(), bytes, mode);

    // files until one does not fit; that one keeps what did
    int files = 0;
    FRESULT res = FR_OK;
    while (res == FR_OK) {
        ASSERT_EQ(files < 100, true);
        File *f = NULL;
        ASSERT_EQ(fm()->fopen((image + "/f" + std::to_string(files) + ".prg").c_str(), FA_WRITE | FA_CREATE_NEW, &f), FR_OK);
        std::vector<uint8_t> data = content(files, file_size);
        uint32_t n = 0;
        res = f->write(&data[0], data.size(), &n);
        fm()->fclose(f);
        files++;
    }
    EXPECT_EQ(res, FR_DISK_FULL);

    Path *p = fm()->get_new_path("test");
    p->cd(image.c_str());
    uint32_t free_blocks = 0, cluster = 0;
    EXPECT_EQ(fm()->get_free(p, free_blocks, cluster), FR_OK);
    fm()->release_path(p);
    EXPECT_EQ(free_blocks, 0u);

    ImageBytes img;
    img.kind = kind;
    img.bytes = read_file(image, bytes);
    ASSERT_EQ((int)img.bytes.size(), bytes);

    // the blocks in use: those of the format, the directory and the files
    std::vector<std::vector<int> > used(img.tracks() + 1);
    for (int t = 1; t <= img.tracks(); t++) {
        used[t].assign(img.sectors(t), 0);
    }
    auto use = [&](int t, int s) {
        ASSERT_EQ(t >= 1 && t <= img.tracks() && s < img.sectors(t), true);
        EXPECT_EQ(used[t][s], 0); // in two chains
        used[t][s] = 1;
    };
    int dir_t, dir_s;
    switch (kind) {
    case D64: use(18, 0); dir_t = 18; dir_s = 1; break;
    case D71:
        use(18, 0); dir_t = 18; dir_s = 1;
        for (int s = 0; s < img.sectors(53); s++) use(53, s);
        break;
    case D81: use(40, 0); use(40, 1); use(40, 2); dir_t = 40; dir_s = 3; break;
    default: // boot block, header, 32 blocks of map, then the directory
        for (int s = 0; s < 34; s++) use(1, s);
        dir_t = 1; dir_s = 34;
        break;
    }

    // a CBM disk keeps this track for the directory
    const int directory_track = (kind == D64 || kind == D71) ? 18 : (kind == D81) ? 40 : 0;
    int found = 0;
    while (dir_t) {
        use(dir_t, dir_s);
        const uint8_t *dir = img.block(dir_t, dir_s);
        for (int i = 0; i < 8; i++) {
            const uint8_t *entry = dir + 32 * i;
            if (!entry[2]) {
                continue;
            }
            // entries are taken in the order the files were made
            int file = found++;
            std::vector<uint8_t> chain;
            for (int t = entry[3], s = entry[4]; t; ) {
                EXPECT_EQ(t != directory_track, true);
                use(t, s);
                const uint8_t *b = img.block(t, s);
                chain.insert(chain.end(), b + 2, b + (b[0] ? 256 : b[1] + 1));
                t = b[0];
                s = b[1];
            }
            // all but the last file are whole; the last one is the beginning of its data
            if (file < files - 1) {
                EXPECT_EQ(chain.size(), file_size);
            }
            EXPECT_EQ(chain.size() <= file_size, true);
            std::vector<uint8_t> want = content(file, chain.size());
            EXPECT_EQ(chain == want, true);
            EXPECT_EQ(read_file(image + "/f" + std::to_string(file) + ".prg", file_size) == want, true);
        }
        dir_t = dir[0];
        dir_s = dir[1];
    }
    EXPECT_EQ(found, files);

    for (int t = 1; t <= img.tracks(); t++) {
        int free_on_track = 0, wrong = 0;
        for (int s = 0; s < img.sectors(t); s++) {
            if (img.map_free(t, s) == (used[t][s] != 0)) {
                wrong++;
            }
            free_on_track += used[t][s] ? 0 : 1;
        }
        EXPECT_EQ(wrong, 0);
        if (img.map_count(t) >= 0) {
            EXPECT_EQ(img.map_count(t), free_on_track);
        }
        if (t != directory_track) {
            EXPECT_EQ(free_on_track, 0);
        }
    }
}

} // namespace

TEST(ImageDataFull, AD64GivesEveryBlock) { fill_with_data(D64, 174848, 0, 100 * 254); }
TEST(ImageDataFull, AD71GivesEveryBlockOfBothSides) { fill_with_data(D71, 349696, 1, 100 * 254); }
TEST(ImageDataFull, AD81GivesEveryBlock) { fill_with_data(D81, 819200, 2, 300 * 254); }
TEST(ImageDataFull, ADnpGivesEveryBlock) { fill_with_data(DNP, 4 * 65536, 3, 100 * 254); }
