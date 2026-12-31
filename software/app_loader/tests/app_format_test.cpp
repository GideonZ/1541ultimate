// Host test of the .u2a header, variant and manifest checks.

#include "app_header.h"
#include "app_manifest.h"
#include "host_test/host_test.h"

#include <string.h>
#include <string>

extern "C" void outbyte(int) {}

static const uint32_t FILE_SIZE = 4096;
static const uint16_t ABI = 2;

static u2p_app_header_t good_header()
{
    u2p_app_header_t h;
    memset(&h, 0, sizeof(h));
    h.magic = U2A_MAGIC;
    h.header_size = U2A_HEADER_SIZE;
    h.format_version = U2A_FORMAT_VERSION;
    h.api_version_min = ABI;
    h.api_version_max = ABI;
    h.variant_count = 2;
    h.variant_table_offset = U2A_HEADER_SIZE;
    h.manifest_offset = 112;
    h.manifest_size = 100;
    return h;
}

static u2p_app_variant_t good_variant(uint16_t arch)
{
    u2p_app_variant_t v;
    memset(&v, 0, sizeof(v));
    v.arch = arch;
    v.load_addr = U2A_LOAD_ADDR;
    v.payload_offset = 1024;
    v.payload_size = 2048;
    v.bss_size = 512;
    return v;
}

static bool header_says(const u2p_app_header_t &h, const char *expected, uint32_t size = FILE_SIZE)
{
    const char *msg = app_header_check(h, size, ABI);
    return expected ? (msg && !strcmp(msg, expected)) : !msg;
}

static bool variant_says(const u2p_app_variant_t &v, const char *expected)
{
    const u2p_app_variant_t *found = NULL;
    const char *msg = app_variant_select(&v, 1, U2A_ARCH_NIOS2, FILE_SIZE, found);
    if (!expected) {
        return !msg && (found == &v);
    }
    return msg && !strcmp(msg, expected) && !found;
}

static std::string manifest_error(const char *text, AppManifest &m)
{
    const char *msg = app_manifest_parse(text, strlen(text) + 1, m);
    return msg ? msg : "";
}

static std::string manifest_error(const std::string &text)
{
    AppManifest m;
    return manifest_error(text.c_str(), m);
}

TEST(AppHeader, AcceptsAGoodFile) { EXPECT_TRUE(header_says(good_header(), NULL)); }

TEST(AppHeader, RefusesWhatIsNoApp)
{
    const char *msg = "This is not a valid app file.";
    u2p_app_header_t h = good_header();
    EXPECT_TRUE(header_says(h, msg, U2A_HEADER_SIZE - 1));
    h.magic++;
    EXPECT_TRUE(header_says(h, msg));
    h = good_header();
    h.header_size = 32;
    EXPECT_TRUE(header_says(h, msg));
}

TEST(AppHeader, RefusesOtherVersions)
{
    u2p_app_header_t h = good_header();
    h.format_version++;
    EXPECT_TRUE(header_says(h, "Unsupported app file format."));
    h = good_header();
    h.api_version_min = h.api_version_max = ABI + 1;
    EXPECT_TRUE(header_says(h, "This app needs a newer firmware."));
    h.api_version_min = h.api_version_max = ABI - 1;
    EXPECT_TRUE(header_says(h, "This app is too old for this firmware."));
    h.api_version_max = ABI + 1;
    EXPECT_TRUE(header_says(h, NULL));
}

TEST(AppHeader, RefusesTablesOutsideTheFile)
{
    const char *msg = "The app file is damaged.";
    u2p_app_header_t h = good_header();
    h.variant_count = 0;
    EXPECT_TRUE(header_says(h, msg));
    h.variant_count = U2A_MAX_VARIANTS + 1;
    EXPECT_TRUE(header_says(h, msg));
    h = good_header();
    h.manifest_size = 0;
    EXPECT_TRUE(header_says(h, NULL, U2A_HEADER_SIZE + 2 * U2A_VARIANT_SIZE));
    EXPECT_TRUE(header_says(h, msg, U2A_HEADER_SIZE + 2 * U2A_VARIANT_SIZE - 1));
    h = good_header();
    h.manifest_offset = FILE_SIZE - h.manifest_size;
    EXPECT_TRUE(header_says(h, NULL));
    h.manifest_offset++;
    EXPECT_TRUE(header_says(h, msg));
    h.manifest_offset = 0xFFFFFFFF;
    EXPECT_TRUE(header_says(h, msg));
}

TEST(AppVariant, PicksTheOneForTheCpu)
{
    u2p_app_variant_t table[2] = {good_variant(U2A_ARCH_NIOS2), good_variant(U2A_ARCH_RISCV32)};
    const u2p_app_variant_t *v = NULL;
    EXPECT_TRUE(app_variant_select(table, 2, U2A_ARCH_RISCV32, FILE_SIZE, v) == NULL);
    EXPECT_TRUE(v == &table[1]);
    const char *msg = app_variant_select(table, 1, U2A_ARCH_RISCV32, FILE_SIZE, v);
    EXPECT_TRUE(msg && !strcmp(msg, "This app has no build for this device."));
    EXPECT_TRUE(v == NULL);
}

TEST(AppVariant, ChecksAddressAndSize)
{
    u2p_app_variant_t v = good_variant(U2A_ARCH_NIOS2);
    EXPECT_TRUE(variant_says(v, NULL));
    v.load_addr += 4;
    EXPECT_TRUE(variant_says(v, "Unsupported app load address."));
    v = good_variant(U2A_ARCH_NIOS2);
    v.bss_size = U2A_AREA_SIZE - v.payload_size;
    EXPECT_TRUE(variant_says(v, NULL));
    v.bss_size++;
    EXPECT_TRUE(variant_says(v, "The app is too large."));
    v.bss_size = 0xFFFFFFFF;
    EXPECT_TRUE(variant_says(v, "The app is too large."));
}

TEST(AppVariant, ChecksThePayloadRange)
{
    const char *msg = "The app file is damaged.";
    u2p_app_variant_t v = good_variant(U2A_ARCH_NIOS2);
    v.payload_offset = FILE_SIZE - v.payload_size;
    EXPECT_TRUE(variant_says(v, NULL));
    v.payload_offset++;
    EXPECT_TRUE(variant_says(v, msg));
    v.payload_offset = 0xFFFFFFFF;
    EXPECT_TRUE(variant_says(v, msg));
    v = good_variant(U2A_ARCH_NIOS2);
    v.entry_offset = v.payload_size;
    EXPECT_TRUE(variant_says(v, msg));
}

TEST(AppManifest, ReadsAllFields)
{
    AppManifest m;
    EXPECT_TRUE(manifest_error("{\"id\":\"crt_tool\",\"name\":\"CRT Tool\",\"version\":\"1.0\",\"other\":1,"
                               "\"filetypes\":[{\"ext\":\"crt\",\"label\":\"Write\",\"action\":\"write\"}],"
                               "\"tasks\":[{\"category\":\"C64 Machine\",\"label\":\"Dump\",\"action\":\"dump\"}]}",
                               m) == "");
    EXPECT_TRUE(!strcmp(m.id, "crt_tool") && !strcmp(m.name, "CRT Tool") && !strcmp(m.version, "1.0"));
    EXPECT_TRUE(m.num_filetypes == 1 && !strcmp(m.filetypes[0].ext, "crt"));
    EXPECT_TRUE(!strcmp(m.filetypes[0].label, "Write") && !strcmp(m.filetypes[0].action, "write"));
    EXPECT_TRUE(m.num_tasks == 1 && !strcmp(m.tasks[0].category, "C64 Machine"));
    EXPECT_TRUE(!strcmp(m.tasks[0].label, "Dump") && !strcmp(m.tasks[0].action, "dump"));
}

TEST(AppManifest, RefusesBadFields)
{
    const std::string rest = ",\"name\":\"N\",\"version\":\"1\"";
    EXPECT_TRUE(manifest_error("{\"id\":\"a\"" + rest + "}") == "");
    EXPECT_TRUE(manifest_error("{\"id\":\"A b\"" + rest + "}") == "invalid id");
    EXPECT_TRUE(manifest_error("{\"id\":\"" + std::string(31, 'a') + "\"" + rest + "}") == "");
    EXPECT_TRUE(manifest_error("{\"id\":\"" + std::string(32, 'a') + "\"" + rest + "}") == "invalid id");
    EXPECT_TRUE(manifest_error("{\"id\":\"a\",\"version\":\"1\"}") == "invalid name");
    EXPECT_TRUE(manifest_error("{\"id\":\"a\",\"name\":\"N\",\"version\":1}") == "invalid version");
    EXPECT_TRUE(manifest_error("{\"id\":\"a\"" + rest + ",\"tasks\":1}") == "invalid tasks");
    EXPECT_TRUE(manifest_error("{\"id\":\"a\"" + rest + ",\"filetypes\":[1]}") == "invalid filetypes entry");
    EXPECT_TRUE(manifest_error("{\"id\":\"a\"" + rest +
                               ",\"filetypes\":[{\"ext\":\".cr\",\"label\":\"L\",\"action\":\"a\"}]}") ==
                "invalid filetypes ext");
    std::string tasks;
    for (int i = 0; i <= APP_MANIFEST_MAX_TASKS; i++) {
        tasks += std::string(i ? "," : "") + "{\"category\":\"C\",\"label\":\"L\",\"action\":\"a\"}";
    }
    EXPECT_TRUE(manifest_error("{\"id\":\"a\"" + rest + ",\"tasks\":[" + tasks + "]}") == "invalid tasks");
}

TEST(AppManifest, RefusesBadText)
{
    AppManifest m;
    EXPECT_TRUE(app_manifest_parse("{}", 2, m) != NULL); // no terminating zero
    EXPECT_TRUE(app_manifest_parse("", 1, m) != NULL);
    EXPECT_TRUE(manifest_error("[]") == "not a JSON object");
    EXPECT_TRUE(manifest_error("{\"id\":") == "not a JSON object");
}
