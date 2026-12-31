// A file of more than 4 GB on exFAT: a position or a size may not lose its upper
// bits, or a write lands at the start of the file. The real FileSystemFAT and FatFs
// on a medium of 16 GB that only keeps the sectors that are written.
#include "../../io/usb/tests/host_test/host_test.h"
#include <map>
#include <string.h>
#include <vector>
#include "../filesystem_fat.h"
#include "../partition.h"

namespace {

const uint32_t MEDIUM_SECTORS = 16u << 21; // 16 GB
const uint64_t GB = 1ULL << 30;

class BlockDevice_Sparse : public BlockDevice
{
    std::map<uint32_t, std::vector<uint8_t> > written;
public:
    BlockDevice_Sparse() { set_state(e_device_ready); }
    DSTATUS init(void) { return 0; }
    DSTATUS status(void) { return 0; }
    DRESULT read(uint8_t *buffer, uint32_t sector, int count)
    {
        for (; count > 0; count--, sector++, buffer += 512) {
            std::map<uint32_t, std::vector<uint8_t> >::iterator it = written.find(sector);
            if (it == written.end()) {
                memset(buffer, 0, 512);
            } else {
                memcpy(buffer, &it->second[0], 512);
            }
        }
        return RES_OK;
    }
    DRESULT write(const uint8_t *buffer, uint32_t sector, int count)
    {
        for (; count > 0; count--, sector++, buffer += 512) {
            written[sector].assign(buffer, buffer + 512);
        }
        return RES_OK;
    }
    DRESULT ioctl(uint8_t command, void *data)
    {
        switch (command) {
        case GET_SECTOR_COUNT: *(uint32_t *)data = MEDIUM_SECTORS; break;
        case GET_SECTOR_SIZE:  *(uint32_t *)data = 512; break;
        case GET_BLOCK_SIZE:   *(uint32_t *)data = 1; break;
        }
        return RES_OK;
    }
};

struct Medium {
    BlockDevice_Sparse blk;
    Partition prt;
    FileSystemFAT fs;
    Medium(BYTE format) : prt(&blk, 0, MEDIUM_SECTORS, 7), fs(&prt)
    {
        std::vector<uint8_t> work(65536);
        MKFS_PARM options = { (BYTE)(format | FM_SFD), 0, 0, 0, 0 };
        // The only volume, so it is drive 0
        if ((f_mkfs("0:", &options, &work[0], work.size()) != FR_OK) || !fs.init()) {
            throw host_test::TestFailure("format of the medium failed");
        }
    }
};

void put(File *f, uint64_t pos, uint8_t value)
{
    uint8_t sector[512];
    uint32_t transferred = 0;
    memset(sector, value, 512);
    EXPECT_EQ(f->seek64(pos), FR_OK);
    EXPECT_EQ(f->write(sector, 512, &transferred), FR_OK);
    EXPECT_EQ(transferred, 512u);
}

int get(File *f, uint64_t pos)
{
    uint8_t sector[512];
    uint32_t transferred = 0;
    if ((f->seek64(pos) != FR_OK) || (f->read(sector, 512, &transferred) != FR_OK) || (transferred != 512)) {
        return -1;
    }
    return sector[0];
}

} // namespace

TEST(ExfatLargeFile, SectorsOnBothSidesOf4GBStayApart)
{
    Medium medium(FM_EXFAT);
    File *f = NULL;
    ASSERT_EQ(medium.fs.file_open("big.hdd", FA_READ | FA_WRITE | FA_CREATE_NEW, &f), FR_OK);
    put(f, 0, 0x11);
    put(f, 512, 0x22);
    put(f, 4 * GB - 512, 0x33);
    put(f, 4 * GB, 0x44);
    put(f, 4 * GB + 512, 0x55);
    put(f, 8 * GB - 512, 0x66);
    EXPECT_EQ(f->get_size64(), 8 * GB);
    EXPECT_EQ(f->close(), FR_OK);

    ASSERT_EQ(medium.fs.file_open("big.hdd", FA_READ, &f), FR_OK);
    EXPECT_EQ(f->get_size64(), 8 * GB);
    EXPECT_EQ(get(f, 0), 0x11);
    EXPECT_EQ(get(f, 512), 0x22);
    EXPECT_EQ(get(f, 4 * GB - 512), 0x33);
    EXPECT_EQ(get(f, 4 * GB), 0x44);
    EXPECT_EQ(get(f, 4 * GB + 512), 0x55);
    EXPECT_EQ(get(f, 8 * GB - 512), 0x66);
    EXPECT_EQ(f->close(), FR_OK);
}

// With the map of the clusters, in a file of one piece and in one of several.
TEST(ExfatLargeFile, TheMapFindsTheSameSectors)
{
    Medium medium(FM_EXFAT);
    File *f = NULL, *other = NULL;
    ASSERT_EQ(medium.fs.file_open("big.hdd", FA_READ | FA_WRITE | FA_CREATE_NEW, &f), FR_OK);
    ASSERT_EQ(medium.fs.file_open("other.bin", FA_READ | FA_WRITE | FA_CREATE_NEW, &other), FR_OK);
    for (int i = 0; i < 10; i++) { // both files grow in turn
        put(f, i * GB / 2, 0x10 + i);
        put(other, i * GB / 8, 0x80 + i);
    }
    put(f, 5 * GB - 512, 0x77);
    f->prepare_random_access();
    for (int i = 9; i >= 0; i--) {
        EXPECT_EQ(get(f, i * GB / 2), 0x10 + i);
        EXPECT_EQ(get(other, i * GB / 8), 0x80 + i);
    }
    put(f, 4 * GB + 1024, 0x5a);
    put(f, 1024, 0x5b);
    EXPECT_EQ(get(f, 4 * GB + 1024), 0x5a);
    EXPECT_EQ(get(f, 1024), 0x5b);
    EXPECT_EQ(get(f, 5 * GB - 512), 0x77);
    EXPECT_EQ(f->get_size64(), 5 * GB);
    EXPECT_EQ(f->close(), FR_OK);
    EXPECT_EQ(other->close(), FR_OK);
}

// FAT32 has no such files: the write is refused and the start is left alone.
TEST(ExfatLargeFile, Fat32DoesNotWriteBeyond4GB)
{
    Medium medium(FM_FAT32);
    File *f = NULL;
    ASSERT_EQ(medium.fs.file_open("big.hdd", FA_READ | FA_WRITE | FA_CREATE_NEW, &f), FR_OK);
    put(f, 0, 0x11);
    uint8_t sector[512];
    uint32_t transferred = 0;
    memset(sector, 0x44, 512);
    f->seek64(4 * GB);
    f->write(sector, 512, &transferred);
    EXPECT_EQ(transferred, 0u);
    EXPECT_EQ(get(f, 0), 0x11);
    EXPECT_EQ(f->close(), FR_OK);
}
