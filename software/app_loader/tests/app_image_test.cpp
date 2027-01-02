// Host test of loading a .u2a file: every refusal with its message, and the memory after a success.

#include "app_api.h"
#include "app_format.h"
#include "app_image.h"
#include "host_test/host_test.h"

extern "C" void outbyte(int) {}

static const char MANIFEST[] = "{\"id\":\"demo\",\"name\":\"Demo\",\"version\":\"1.0\"}";

struct Image
{
    u2p_app_header_t header;
    u2p_app_variant_t variants[2];
    std::string manifest;
    std::string code[2];
    AppManifest result;
    uint32_t entry;
    uint8_t area[2048];

    Image() : manifest(MANIFEST, sizeof(MANIFEST)), entry(0)
    {
        memset(&header, 0, sizeof(header));
        memset(variants, 0, sizeof(variants));
        for (int i = 0; i < 1000; i++) { // more than one read block, and not a multiple of it
            code[0] += (char)(i * 7);
            code[1] += (char)(i * 13);
        }
        header.magic = U2A_MAGIC;
        header.header_size = U2A_HEADER_SIZE;
        header.format_version = U2A_FORMAT_VERSION;
        header.api_version_min = header.api_version_max = U2P_ABI_MAJOR;
        header.variant_count = 2;
        header.variant_table_offset = U2A_HEADER_SIZE;
        header.manifest_offset = U2A_HEADER_SIZE + sizeof(variants);
        header.manifest_size = manifest.size();
        for (int i = 0; i < 2; i++) {
            variants[i].arch = i ? U2A_ARCH_RISCV32 : U2A_ARCH_NIOS2;
            variants[i].load_addr = U2A_LOAD_ADDR;
            variants[i].entry_offset = 4 + i;
            variants[i].payload_offset = header.manifest_offset + manifest.size() + i * 1000;
            variants[i].payload_size = 1000;
            variants[i].bss_size = 500;
        }
    }

    std::string bytes()
    {
        return std::string((char *)&header, sizeof(header)) + std::string((char *)variants, sizeof(variants)) +
               manifest + code[0] + code[1];
    }

    std::string load(std::string data, uint16_t arch = U2A_ARCH_RISCV32)
    {
        memset(area, 0xEE, sizeof(area));
        File file(data);
        const char *error = app_image_load(&file, arch, area, result, entry);
        return error ? error : "";
    }

    bool untouched()
    {
        for (unsigned int i = 0; i < sizeof(area); i++) {
            if (area[i] != 0xEE) {
                return false;
            }
        }
        return true;
    }
};

TEST(AppImage, LoadsTheVariantOfTheCpu)
{
    Image image;
    for (int i = 0; i < 2; i++) {
        EXPECT_TRUE(image.load(image.bytes(), i ? U2A_ARCH_RISCV32 : U2A_ARCH_NIOS2) == "");
        EXPECT_TRUE(!memcmp(image.area, image.code[i].data(), 1000));
        for (int n = 1000; n < 1500; n++) {
            EXPECT_EQ(0, (int)image.area[n]);
        }
        EXPECT_EQ(0xEE, (int)image.area[1500]);
        EXPECT_EQ(4 + i, (int)image.entry);
        EXPECT_TRUE(!strcmp(image.result.id, "demo"));
    }
}

TEST(AppImage, LoadsAnAppWithoutManifest)
{
    Image image;
    image.header.manifest_size = 0;
    EXPECT_TRUE(image.load(image.bytes()) == "");
    EXPECT_TRUE(image.result.id[0] == 0);
}

TEST(AppImage, RefusesWithoutTouchingTheArea)
{
    Image other;
    EXPECT_TRUE(other.load("") == "This is not a valid app file.");
    EXPECT_TRUE(other.load(std::string(500, 'x')) == "This is not a valid app file.");
    EXPECT_TRUE(other.load(other.bytes(), 9) == "This app has no build for this device.");
    EXPECT_TRUE(other.untouched());

    Image newer;
    newer.header.api_version_min = newer.header.api_version_max = U2P_ABI_MAJOR + 1;
    EXPECT_TRUE(newer.load(newer.bytes()) == "This app needs a newer firmware.");
    EXPECT_TRUE(newer.untouched());

    Image large;
    large.variants[1].bss_size = U2A_AREA_SIZE;
    EXPECT_TRUE(large.load(large.bytes()) == "The app is too large.");
    EXPECT_TRUE(large.untouched());

    Image cut;
    EXPECT_TRUE(cut.load(cut.bytes().substr(0, cut.bytes().size() - 1)) == "The app file is damaged.");
    EXPECT_TRUE(cut.untouched());

    Image manifest;
    manifest.manifest[2] = 'x'; // no "id" any more
    EXPECT_TRUE(manifest.load(manifest.bytes()) == "The app manifest is not valid.");
    EXPECT_TRUE(manifest.untouched());
}

TEST(AppImage, ReportsReadErrors)
{
    Image image;
    std::string data = image.bytes();
    File file(data);
    file.broken = true;
    const char *error = app_image_load(&file, U2A_ARCH_RISCV32, image.area, image.result, image.entry);
    EXPECT_TRUE(error && !strcmp(error, "Cannot read the app file."));
}
