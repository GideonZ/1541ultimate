/*
 * Host test of the SID file handling (software/filetypes/filetype_sid.cc), built as it is
 * against the stand-ins of sid_env.h (see the Makefile).
 *
 * The SID file format is described in SID_file_format.txt of HVSC (V1-V5, last updated
 * 2026-10-09). The test covers what the firmware reads from a SID header and what it hands
 * to the SID player cartridge:
 * - the v5 metadata: name, author and released as strings of variable length
 * - the v5 multi-SID configuration: the SID addresses, the panning and the FM OPL range
 * - the v5 song length table at the end of the file
 * - the header the player gets: the fields a version does not define are cleared, the
 *   SID chips are given in the v3/v4 layout and the load address is where the player
 *   reads it, without touching the C64 data
 * - the SID chip information for the player at $B200 of the cartridge
 */
#include <algorithm> // before filetype_sid.cc, which defines a swap macro
#include "sid_env.h"
#include "filetype_sid.cc" // the copy in output/shadow, see the Makefile

// The binaries of the player cartridges, which the firmware links in with a start and an end
// symbol each: the firmware takes the size from the distance between the two.
asm(".data\n"
    ".globl _sidcrt_bin_start\n_sidcrt_bin_start: .space 64\n.globl _sidcrt_bin_end\n_sidcrt_bin_end: .byte 0\n"
    ".globl _muscrt_bin_start\n_muscrt_bin_start: .space 64\n.globl _muscrt_bin_end\n_muscrt_bin_end: .byte 0\n"
    ".globl _musplayer_bin_start\n_musplayer_bin_start: .space 64\n.globl _musplayer_bin_end\n_musplayer_bin_end: .byte 0\n"
    ".text\n");
uint8_t _basic_bin_start[8192];

namespace {

uint8_t sid_rom_area[16384];
uint8_t mus_rom_area[16384];

const int HEADER = 0x340; // where the firmware puts the header for a tune that loads from $03C0
const int SONG_LENGTHS = 0x3000; // in the ROM area of the cartridge, before it is started

void setup()
{
    reset_world();
    memset(sid_rom_area, 0xEE, sizeof(sid_rom_area));
    memset(mus_rom_area, 0xEE, sizeof(mus_rom_area));
    sid_cart.name = "SID Player Cartridge";
    sid_cart.custom_addr = sid_rom_area;
    mus_cart.name = "MUS Player Cartridge";
    mus_cart.custom_addr = mus_rom_area;
}

// A SID file: the header, followed by the C64 data
struct Sid {
    std::vector<uint8_t> b;

    Sid(int version, const char *magic = "PSID") : b((version == 1) ? 0x76 : 0x7C, 0)
    {
        memcpy(&b[0], magic, 4);
        put16(0x04, version);
        put16(0x06, b.size());
        put16(0x0E, 1); // songs
        put16(0x10, 1); // start song
        text(0x16, "NAME");
        text(0x36, "AUTHOR");
        text(0x56, "2026 RELEASED");
    }
    void put16(int offset, int value)
    {
        b[offset] = uint8_t(value >> 8);
        b[offset + 1] = uint8_t(value);
    }
    void text(int offset, const char *s)
    {
        memset(&b[offset], 0, 32);
        memcpy(&b[offset], s, strlen(s));
    }
    void flags(int value) { put16(0x76, value); }
    void songs(int n) { put16(0x0E, n); }
    // the C64 data, with the load address in front of it when the header has none
    void data(uint16_t load, size_t length, bool prefix = true)
    {
        if (prefix) {
            b.push_back(uint8_t(load));
            b.push_back(uint8_t(load >> 8));
        } else {
            put16(0x08, load);
        }
        for (size_t i = 0; i < length; i++) {
            b.push_back(uint8_t(0xA0 + i));
        }
    }
    void append(const std::vector<uint8_t> &bytes) { b.insert(b.end(), bytes.begin(), bytes.end()); }
};

// plays the file with the given SSL file, as the REST API and the menu do
SubsysResultCode_e play(FileTypeSID &sid, const Sid &file, UserInterface *ui = NULL, int function = SIDFILE_PLAY_MAIN)
{
    world.files["t.sid"] = file.b;
    SubsysCommand cmd(ui, -1, function, 0);
    return sid.execute(&cmd);
}

SubsysResultCode_e play(const Sid &file)
{
    FileTypeSID sid("t.sid", "t.ssl", false);
    return play(sid, file);
}

// the header that the player cartridge reads, converted to little endian by the firmware
const uint8_t *player_header() { return &world.c64[HEADER]; }

int cart_mode(const cart_def *cart) { return (int)(intptr_t)cart; } // as the firmware passes it

bool started(const cart_def *cart)
{
    return (world.started_carts.size() == 1) && (world.started_carts[0] == cart_mode(cart));
}

std::string hex(const uint8_t *p, int n)
{
    std::string s;
    char b[4];
    for (int i = 0; i < n; i++) {
        snprintf(b, sizeof(b), "%02X", p[i]);
        s += (i ? " " : "");
        s += b;
    }
    return s;
}

// processes a header the way the browser and the player do, without playing it
struct Header {
    FileTypeSID sid;
    SubsysResultCode_e result;
    Header(const Sid &file) : sid("t.sid", "t.ssl", false)
    {
        memset(sid.sid_header, 0, sizeof(sid.sid_header));
        memcpy(sid.sid_header, &file.b[0], std::min(file.b.size(), (size_t)0x7E));
        result = sid.processHeader();
    }
    uint16_t flags() const { return (uint16_t(sid.sid_header[0x76]) << 8) | sid.sid_header[0x77]; }
};

} // namespace

// ==== v5 metadata ==========================================================================

namespace {

// writes name, author and released as the spec recommends to the writers of a v5 header
// (WRITER RECOMMENDATIONS), returns false where it reports an error
bool write_v5_metadata(Sid &file, const std::string &name, const std::string &author, const std::string &released)
{
    int n = name.size(), a = author.size(), r = released.size();
    int author_offset, released_offset;
    if (((n > 32) || (a > 32) || (r > 32)) && (n + a + r + 2 > 96)) {
        return false;
    } else if ((n <= 32) && (a <= 32) && (r <= 32)) {
        author_offset = 0x36;
        released_offset = 0x56;
    } else if ((r <= 32) && (n + a + 2 <= 64)) {
        author_offset = 0x16 + n + 1 + (64 - n - a - 2) / 2;
        released_offset = 0x56;
    } else if ((n < 32) && (a + r + 1 <= 64)) {
        author_offset = 0x36;
        released_offset = 0x76 - r;
    } else {
        author_offset = 0x16 + n + 1 + (96 - n - a - r - 2) / 2;
        released_offset = 0x76 - r;
    }
    memset(&file.b[0x16], 0, 96);
    memcpy(&file.b[0x16], name.data(), n);
    memcpy(&file.b[author_offset], author.data(), a);
    memcpy(&file.b[released_offset], released.data(), r);
    return true;
}

std::string field(const uint8_t *header, int offset)
{
    return std::string((const char *)&header[offset], strnlen((const char *)&header[offset], 32));
}

// name, author and released one after another from +16 without terminators, nulls up to +76,
// and the offsets of author and released at +7C and +7D, as the player reads them
void expect_player_fields(const uint8_t *header, const std::string &name, const std::string &author,
                          const std::string &released)
{
    std::string area = name + author + released;
    EXPECT_EQ(std::string((const char *)&header[0x16], area.size()), area);
    for (int i = 0x16 + area.size(); i < 0x76; i++) {
        EXPECT_EQ((int)header[i], 0);
    }
    EXPECT_EQ((int)header[0x7C], 0x16 + (int)name.size());
    EXPECT_EQ((int)header[0x7D], 0x16 + (int)(name.size() + author.size()));
}

void check_v5_layout(const std::string &name, const std::string &author, const std::string &released)
{
    Sid file(5);
    ASSERT_TRUE(write_v5_metadata(file, name, author, released));
    uint8_t header[0x80];
    memset(header, 0, sizeof(header));
    memcpy(header, &file.b[0], 0x7C);
    char full[3][METADATA_SIZE + 1];
    EXPECT_TRUE(readV5Metadata(header, full));
    EXPECT_EQ(std::string(full[0]), name);
    EXPECT_EQ(std::string(full[1]), author);
    EXPECT_EQ(std::string(full[2]), released);
    writePlayerMetadata(header, full);
    expect_player_fields(header, name, author, released);
}

} // namespace

TEST(SidV5Metadata, fields_of_at_most_32_characters)
{
    check_v5_layout("Short", "Author", "2026 Group");
}

TEST(SidV5Metadata, a_long_name_and_author_share_the_first_64_bytes)
{
    check_v5_layout(std::string(40, 'N'), std::string(20, 'A'), "2026 Group");
}

TEST(SidV5Metadata, a_long_released_ends_at_the_end_of_the_area)
{
    check_v5_layout("Name", std::string(20, 'A'), std::string(40, 'R'));
}

TEST(SidV5Metadata, three_strings_share_the_whole_area)
{
    check_v5_layout(std::string(40, 'N'), std::string(30, 'A'), std::string(20, 'R'));
}

TEST(SidV5Metadata, released_may_fill_the_area_without_a_terminator)
{
    check_v5_layout(std::string(40, 'N'), std::string(30, 'A'), std::string(24, 'R'));
}

TEST(SidV5Metadata, the_fallback_example_of_the_spec_keeps_the_fixed_fields)
{
    Sid file(5);
    file.text(0x16, "TitleThatIsExactly32OfCharacters");
    file.text(0x36, "Author");
    file.text(0x56, "Released");
    uint8_t header[0x80];
    memcpy(header, &file.b[0], 0x7C);
    char full[3][METADATA_SIZE + 1];
    EXPECT_FALSE(readV5Metadata(header, full));
    readMetadata(header, 5, full);
    EXPECT_EQ(std::string(full[0]), std::string("TitleThatIsExactly32OfCharacters"));
    EXPECT_EQ(std::string(full[1]), std::string("Author"));
    EXPECT_EQ(std::string(full[2]), std::string("Released"));
}

TEST(SidV5Metadata, a_missing_field_falls_back_to_the_fixed_fields)
{
    Sid file(5);
    memset(&file.b[0x16], 0, 96);
    memcpy(&file.b[0x16], "Name", 4);
    memcpy(&file.b[0x36], "Author", 6); // no released
    uint8_t header[0x80];
    memcpy(header, &file.b[0], 0x7C);
    char full[3][METADATA_SIZE + 1];
    EXPECT_FALSE(readV5Metadata(header, full));
    readMetadata(header, 5, full);
    EXPECT_EQ(std::string(full[0]), std::string("Name"));
    EXPECT_EQ(std::string(full[1]), std::string("Author"));
    EXPECT_EQ(std::string(full[2]), std::string(""));
}

TEST(SidV5Metadata, a_name_without_terminator_falls_back_to_the_fixed_fields)
{
    Sid file(5);
    memset(&file.b[0x16], 'X', 96);
    uint8_t header[0x80];
    memcpy(header, &file.b[0], 0x7C);
    char full[3][METADATA_SIZE + 1];
    EXPECT_FALSE(readV5Metadata(header, full));
    readMetadata(header, 5, full);
    for (int f = 0; f < 3; f++) {
        EXPECT_EQ(std::string(full[f]), std::string(32, 'X'));
    }
}

TEST(SidV5Metadata, is_only_read_from_a_v5_header)
{
    Sid v4(4), v5(5);
    ASSERT_TRUE(write_v5_metadata(v4, std::string(40, 'N'), "Author", "2026"));
    ASSERT_TRUE(write_v5_metadata(v5, std::string(40, 'N'), "Author", "2026"));
    Header h4(v4), h5(v5);
    EXPECT_EQ(std::string(h4.sid.metadata[0]), std::string(32, 'N')); // the fixed field
    EXPECT_EQ(std::string(h5.sid.metadata[0]), std::string(40, 'N'));
    EXPECT_EQ(std::string(h5.sid.metadata[1]), std::string("Author"));
}

TEST(SidMetadata, the_fixed_fields_of_32_characters_fill_the_area_for_the_player)
{
    Sid file(2);
    std::string n(32, 'N'), a(32, 'A'), r = "1987 " + std::string(27, 'R');
    memcpy(&file.b[0x16], n.data(), 32);
    memcpy(&file.b[0x36], a.data(), 32);
    memcpy(&file.b[0x56], r.data(), 32);
    Header h(file);
    EXPECT_EQ(std::string(h.sid.metadata[0]), n);
    EXPECT_EQ(std::string(h.sid.metadata[1]), a);
    EXPECT_EQ(std::string(h.sid.metadata[2]), r);
    writePlayerMetadata(h.sid.sid_header, h.sid.metadata);
    expect_player_fields(h.sid.sid_header, n, a, r);
}

TEST(SidMetadata, the_player_gets_the_fields_one_after_another)
{
    setup();
    Sid file(2);
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    expect_player_fields(player_header(), "NAME", "AUTHOR", "2026 RELEASED");
}

TEST(SidMetadata, the_player_gets_the_complete_v5_fields)
{
    setup();
    Sid file(5);
    std::string name = "A Name Of Forty Characters For The Info!", released = "2026 " + std::string(35, 'P');
    ASSERT_TRUE(write_v5_metadata(file, name, "Author", released));
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    expect_player_fields(player_header(), name, "Author", released);
}

TEST(SidMetadata, an_empty_author_has_no_length)
{
    setup();
    Sid file(2);
    file.text(0x36, "");
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    expect_player_fields(player_header(), "NAME", "", "2026 RELEASED");
}

TEST(SidV5Metadata, show_info_shows_the_full_strings)
{
    setup();
    Sid file(5);
    std::string name = "A Name Of Forty Characters For The Info!";
    ASSERT_TRUE(write_v5_metadata(file, name, "Author", "2026 Group"));
    file.data(0x1000, 16);
    world.files["t.sid"] = file.b;
    FileTypeSID sid("t.sid", "t.ssl", false);
    EXPECT_EQ(sid.readHeader(), 0);
    EXPECT_EQ(sid.processHeader(), SSRET_OK);
    UserInterface ui;
    SubsysCommand cmd(&ui, -1, SIDFILE_SHOW_INFO, 0);
    EXPECT_EQ(sid.execute(&cmd), SSRET_OK);
    EXPECT_TRUE(world.editor.find(name + "\nAuthor\n2026 Group\n") != std::string::npos);
    EXPECT_TRUE(world.editor.find("Format: PSID V5") != std::string::npos);
}

// ==== v5 multi-SID configuration ===========================================================

namespace {

std::string addresses(uint8_t config, uint8_t start)
{
    uint8_t a[MAX_SID_CHIPS];
    int n = getV5SidAddresses(config, start, a);
    if (n < 0) {
        return "invalid";
    }
    return hex(a, n);
}

} // namespace

TEST(SidV5Addresses, a_single_sid_is_at_d400)
{
    EXPECT_EQ(addresses(0x00, 0x00), std::string("40"));
}

TEST(SidV5Addresses, follow_the_single_step_configurations)
{
    EXPECT_EQ(addresses(0x05, 0), std::string("40 42 44 46 48"));
    EXPECT_EQ(addresses(0x15, 0), std::string("40 44 48 4C 50"));
    EXPECT_EQ(addresses(0x25, 0), std::string("40 48 50 58 60"));
    EXPECT_EQ(addresses(0x36, 0), std::string("40 50 60 70 E0 F0"));
}

TEST(SidV5Addresses, follow_the_alternating_step_configurations)
{
    EXPECT_EQ(addresses(0x45, 0), std::string("40 42 48 4A 50"));
    EXPECT_EQ(addresses(0x55, 0), std::string("40 42 50 52 60"));
    EXPECT_EQ(addresses(0x64, 0), std::string("40 50 E0 F0"));
}

TEST(SidV5Addresses, resume_at_de00_with_the_rest_of_the_step)
{
    EXPECT_EQ(addresses(0x2C, 0), std::string("40 48 50 58 60 68 70 78 E0 E8 F0 F8"));
    EXPECT_EQ(addresses(0x23, 0x7C), std::string("40 7C E4")); // $D7C0 + $80 = $D840: $DE40
}

TEST(SidV5Addresses, reject_more_sids_than_the_configuration_can_generate)
{
    // the maximum number of SID chips per configuration, from the table of the spec
    const int max_chips[7] = { 15, 15, 12, 6, 15, 12, 4 };
    for (int config = 0; config < 7; config++) {
        uint8_t a[MAX_SID_CHIPS];
        EXPECT_EQ(getV5SidAddresses(uint8_t((config << 4) | max_chips[config]), 0, a), max_chips[config]);
        if (max_chips[config] < 15) {
            EXPECT_EQ(getV5SidAddresses(uint8_t((config << 4) | (max_chips[config] + 1)), 0, a), -1);
        }
    }
}

TEST(SidV5Addresses, start_at_sid_address_config_start)
{
    EXPECT_EQ(addresses(0x33, 0xE0), std::string("40 E0 F0")); // example 1 of the spec
    EXPECT_EQ(addresses(0x34, 0xE0), std::string("invalid"));
    EXPECT_EQ(addresses(0x04, 0x60), std::string("40 60 62 64")); // example 2 of the spec
    // alternating: the first listed step from SID #2 to SID #3
    EXPECT_EQ(addresses(0x44, 0x50), std::string("40 50 52 58"));
}

TEST(SidV5Addresses, an_invalid_start_uses_the_standard_start)
{
    EXPECT_EQ(addresses(0x13, 0x43), std::string("40 44 48")); // odd
    EXPECT_EQ(addresses(0x13, 0x80), std::string("40 44 48")); // $D800
    EXPECT_EQ(addresses(0x13, 0x40), std::string("40 44 48")); // $D400, SID #1
}

TEST(SidV5Addresses, reject_one_sid_and_the_reserved_configurations)
{
    EXPECT_EQ(addresses(0x01, 0), std::string("invalid"));
    EXPECT_EQ(addresses(0x72, 0), std::string("invalid"));
    EXPECT_EQ(addresses(0xF2, 0), std::string("invalid"));
}

namespace {

struct PanCase {
    int mode, layout, count;
    const char *expected;
};

const PanCase pan_cases[] = {
#include "sid_v5_panning.inc"
};

} // namespace

TEST(SidV5Panning, matches_every_table_of_the_spec)
{
    EXPECT_EQ((int)(sizeof(pan_cases) / sizeof(pan_cases[0])), 4 * 4 * 15);
    for (size_t c = 0; c < sizeof(pan_cases) / sizeof(pan_cases[0]); c++) {
        const PanCase &p = pan_cases[c];
        t_sid_definition sids[MAX_SID_CHIPS];
        memset(sids, 0, sizeof(sids));
        setV5Panning(uint16_t((p.layout << FLAGS_PANNING_LAYOUT_SHIFT) | (p.mode << FLAGS_PANNING_MODE_SHIFT)), p.count, sids);
        std::string got;
        for (int i = 0; i < p.count; i++) {
            const char *names = "?LCR";
            got += (i ? "-" : "");
            got += names[sids[i].panning & 3];
        }
        if (got != p.expected) {
            char msg[160];
            snprintf(msg, sizeof(msg), "mode %d, layout %d, %d SIDs: %s, the spec has %s", p.mode, p.layout,
                     p.count, got.c_str(), p.expected);
            ::host_test::record_failure(msg, false);
        }
    }
}

namespace {

// the SID chips of a header: address and model per SID, and the panning for v5
std::string sid_config(const Sid &file)
{
    uint8_t header[0x80];
    memset(header, 0, sizeof(header));
    memcpy(header, &file.b[0], 0x7C);
    int version = (header[4] << 8) | header[5];
    t_sid_definition sids[MAX_SID_CHIPS];
    int n = getSidConfig(header, version, sids);
    if (n < 0) {
        return "invalid";
    }
    std::string s;
    char b[16];
    for (int i = 0; i < n; i++) {
        snprintf(b, sizeof(b), "%s%02X/%d%c", i ? " " : "", sids[i].baseAddress, sids[i].sidType, "-LCR"[sids[i].panning & 3]);
        s += b;
    }
    return s;
}

} // namespace

TEST(SidConfig, v1_and_v2_have_one_sid)
{
    Sid v1(1);
    EXPECT_EQ(sid_config(v1), std::string("40/0-"));
    Sid v2(2);
    v2.flags(0x0020);   // SID 1: 8580
    v2.b[0x7A] = 0x42;  // reserved in v2
    v2.b[0x7B] = 0x44;
    EXPECT_EQ(sid_config(v2), std::string("40/2-"));
}

TEST(SidConfig, v3_and_v4_name_the_second_and_third_sid)
{
    Sid v3(3);
    v3.flags(0x0090);   // SID 1: 6581, SID 2: 8580
    v3.b[0x7A] = 0x42;
    v3.b[0x7B] = 0x50;  // reserved in v3
    EXPECT_EQ(sid_config(v3), std::string("40/1- 42/2-"));

    Sid v4(4);
    v4.flags(0x0210);   // SID 1: 6581, SID 2: unknown, SID 3: 8580
    v4.b[0x7A] = 0x42;
    v4.b[0x7B] = 0xE0;
    EXPECT_EQ(sid_config(v4), std::string("40/1- 42/0- E0/2-"));
}

TEST(SidConfig, invalid_v3_and_v4_addresses_mean_no_sid)
{
    const uint8_t invalid[] = { 0x00, 0x41, 0x43, 0x80, 0xDE };
    for (size_t i = 0; i < sizeof(invalid); i++) {
        Sid v4(4);
        v4.b[0x7A] = invalid[i];
        v4.b[0x7B] = 0x44;
        EXPECT_EQ(sid_config(v4), std::string("40/0- 44/0-"));
    }
    Sid same(4);
    same.b[0x7A] = 0x42;
    same.b[0x7B] = 0x42; // the third SID can't be at the address of the second
    EXPECT_EQ(sid_config(same), std::string("40/0- 42/0-"));
}

TEST(SidConfig, v5_sids_have_the_model_of_sid_1_and_a_panning)
{
    Sid v5(5);
    v5.flags(0x0360);   // SID 1: 8580, bits 6-9: L/C/R (01) spread (11) - not the v3/v4 models
    v5.b[0x7A] = 0x03;  // 3 SIDs, configuration 0
    EXPECT_EQ(sid_config(v5), std::string("40/2L 42/2C 44/2R"));
}

TEST(SidConfig, v5_rejects_a_sid_in_the_fm_opl_range)
{
    Sid v5(5);
    v5.flags(0x0800);   // FM OPL
    v5.b[0x7A] = 0x35;  // 5 SIDs, configuration 3: up to $DE00
    EXPECT_EQ(sid_config(v5), std::string("40/0L 50/0R 60/0L 70/0R E0/0L"));
    v5.b[0x7A] = 0x36;  // 6 SIDs: the sixth is at $DF00
    EXPECT_EQ(sid_config(v5), std::string("invalid"));
    v5.flags(0x0000);
    EXPECT_EQ(sid_config(v5), std::string("40/0L 50/0R 60/0L 70/0R E0/0L F0/0R"));
}

// ==== v5 song lengths ======================================================================

namespace {

std::string song_length(uint8_t mm, uint8_t ss, uint8_t ms_hi, uint8_t ms_lo)
{
    const uint8_t entry[4] = { mm, ss, ms_hi, ms_lo };
    uint8_t ssl[2];
    convertV5SongLength(entry, ssl);
    char b[8];
    snprintf(b, sizeof(b), "%02X:%02X", ssl[0], ssl[1]);
    return b;
}

} // namespace

TEST(SidV5SongLengths, round_to_seconds)
{
    // the example of the spec: /MUSICIANS/H/Hubbard_Rob/Human_Race.sid
    EXPECT_EQ(song_length(0x02, 0x44, 0x05, 0x54), std::string("02:45")); // 2:44.554
    EXPECT_EQ(song_length(0x01, 0x16, 0x08, 0x10), std::string("01:17")); // 1:16.810
    EXPECT_EQ(song_length(0x01, 0x04, 0x01, 0x58), std::string("01:04")); // 1:04.158
    EXPECT_EQ(song_length(0x02, 0x59, 0x04, 0x22), std::string("02:59")); // 2:59.422
    EXPECT_EQ(song_length(0x01, 0x43, 0x04, 0x99), std::string("01:43")); // 1:43.499
    EXPECT_EQ(song_length(0x00, 0x59, 0x05, 0x00), std::string("01:00")); // 0:59.500
}

TEST(SidV5SongLengths, a_song_under_one_second_plays_for_one_second)
{
    EXPECT_EQ(song_length(0x00, 0x00, 0x00, 0x01), std::string("00:01"));
    EXPECT_EQ(song_length(0x00, 0x00, 0x00, 0x00), std::string("00:00")); // the default length
}

TEST(SidV5SongLengths, stop_at_99_59)
{
    EXPECT_EQ(song_length(0x99, 0x59, 0x09, 0x99), std::string("99:59"));
}

TEST(SidV5SongLengths, invalid_entries_select_the_default)
{
    EXPECT_EQ(song_length(0xA0, 0x00, 0x00, 0x00), std::string("00:00")); // minutes not BCD
    EXPECT_EQ(song_length(0x01, 0x60, 0x00, 0x00), std::string("00:00")); // 60 seconds
    EXPECT_EQ(song_length(0x01, 0x1A, 0x00, 0x00), std::string("00:00")); // seconds not BCD
    EXPECT_EQ(song_length(0x01, 0x00, 0x10, 0x00), std::string("00:00")); // the top digit of the ms is not 0
    EXPECT_EQ(song_length(0x01, 0x00, 0x0A, 0x00), std::string("00:00")); // ms not BCD
    EXPECT_EQ(song_length(0x01, 0x00, 0x00, 0x0A), std::string("00:00")); // ms not BCD
}

// ==== the header ===========================================================================

TEST(SidHeader, rejects_unknown_versions_and_short_data_offsets)
{
    Sid v0(2), v6(2), offset(2);
    v0.put16(0x04, 0);
    v6.put16(0x04, 6);
    offset.put16(0x06, 0x0075);
    EXPECT_EQ(Header(v0).result, SSRET_ERROR_IN_FILE_FORMAT);
    EXPECT_EQ(Header(v6).result, SSRET_ERROR_IN_FILE_FORMAT);
    EXPECT_EQ(Header(offset).result, SSRET_ERROR_IN_FILE_FORMAT);
}

TEST(SidHeader, v1_becomes_an_empty_v2_header)
{
    Sid v1(1);
    Header h(v1);
    EXPECT_EQ(h.result, SSRET_OK);
    EXPECT_EQ(h.sid.header_version, 2);
    EXPECT_EQ((int)h.sid.sid_header[0x05], 2);
    for (int i = 0x76; i < 0x7C; i++) {
        EXPECT_EQ((int)h.sid.sid_header[i], 0);
    }
}

TEST(SidHeader, v1_ignores_the_bytes_after_the_strings_also_with_data_offset_7c)
{
    // what lies at +76-+7B of a v1 file is no header field, even when the data starts at +7C
    Sid v1(1);
    v1.put16(0x06, 0x7C);
    const uint8_t junk[6] = { 0xFF, 0xFF, 0x12, 0x34, 0x56, 0x78 }; // MUS flag, NTSC, free pages, SIDs
    v1.b.insert(v1.b.end(), junk, junk + 6);
    Header h(v1);
    EXPECT_EQ(h.result, SSRET_OK);
    EXPECT_EQ(h.sid.header_version, 2);
    EXPECT_FALSE(h.sid.mus_file);
    for (int i = 0x76; i < 0x7C; i++) {
        EXPECT_EQ((int)h.sid.sid_header[i], 0);
    }
}

TEST(SidHeader, a_short_data_offset_becomes_an_empty_v2_header)
{
    Sid v3(3);
    v3.put16(0x06, 0x76);
    v3.flags(0x00FE);
    v3.b[0x7A] = 0x42;
    Header h(v3);
    EXPECT_EQ(h.result, SSRET_OK);
    EXPECT_EQ(h.sid.header_version, 2);
    EXPECT_EQ((int)h.flags(), 0);
    EXPECT_EQ((int)h.sid.sid_header[0x7A], 0);
}

TEST(SidHeader, clears_the_flags_that_the_version_does_not_define)
{
    // bit 0 (MUS data) is left out: that header is replaced for the MUS player
    const int expected[6] = { 0, 0, 0x003E, 0x00FE, 0x03FE, 0x0FFE };
    for (int version = 2; version <= 5; version++) {
        Sid file(version);
        file.flags(0xFFFE);
        Header h(file);
        EXPECT_EQ(h.result, SSRET_OK);
        EXPECT_EQ((int)h.flags(), expected[version]);
    }
}

TEST(SidHeader, page_length_is_zero_without_a_free_page_range)
{
    // startPage 0: the memory outside the load range is free, $FF: not a single free page.
    // pageLength must be 0 then; the player would put itself at $FF00 for startPage $FF.
    const uint8_t start_pages[3] = { 0x00, 0xFF, 0x20 };
    const uint8_t expected[3] = { 0x00, 0x00, 0x06 };
    for (int i = 0; i < 3; i++) {
        Sid file(2);
        file.b[0x78] = start_pages[i];
        file.b[0x79] = 0x06;
        Header h(file);
        EXPECT_EQ(h.result, SSRET_OK);
        EXPECT_EQ((int)h.sid.sid_header[0x78], (int)start_pages[i]);
        EXPECT_EQ((int)h.sid.sid_header[0x79], (int)expected[i]);
    }
}

TEST(SidHeader, only_v5_has_embedded_song_lengths)
{
    Sid v4(4), v5(5);
    v4.flags(0x0400);
    v5.flags(0x0400);
    v4.songs(3);
    v5.songs(3);
    EXPECT_EQ(Header(v4).sid.song_length_entries, 0);
    EXPECT_EQ(Header(v5).sid.song_length_entries, 3);
}

TEST(SidHeader, an_invalid_number_of_songs_is_one_song)
{
    const int songs[2] = { 0, 257 };
    for (int i = 0; i < 2; i++) {
        Sid file(5);
        file.flags(0x0400);
        file.songs(songs[i]);
        Header h(file);
        EXPECT_EQ(h.result, SSRET_OK);
        EXPECT_EQ(h.sid.number_of_songs, 1);
        EXPECT_EQ((int)h.sid.sid_header[0x0F], 1);
        EXPECT_EQ(h.sid.song_length_entries, 0); // the size of the table is unknown
    }
}

TEST(SidHeader, an_invalid_start_song_is_song_one)
{
    const int start[2] = { 0, 4 };
    for (int i = 0; i < 2; i++) {
        Sid file(2);
        file.songs(3);
        file.put16(0x10, start[i]);
        Header h(file);
        EXPECT_EQ((int)h.sid.sid_header[0x10], 0);
        EXPECT_EQ((int)h.sid.sid_header[0x11], 1);
    }
}

TEST(SidHeader, rejects_an_invalid_v5_multi_sid_configuration)
{
    Sid reserved(5), fm(5);
    reserved.b[0x7A] = 0x72;
    fm.flags(0x0800);
    fm.b[0x7A] = 0x36;
    EXPECT_EQ(Header(reserved).result, SSRET_ERROR_IN_FILE_FORMAT);
    EXPECT_EQ(Header(fm).result, SSRET_ERROR_IN_FILE_FORMAT);
}

// ==== what the player gets =================================================================

TEST(SidPlayer, the_load_address_in_front_of_the_data_is_not_loaded)
{
    setup();
    Sid file(2);
    file.data(0x1000, 32);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_TRUE(started(&sid_cart));
    EXPECT_EQ((int)world.c64[0x0FFF], 0);
    for (int i = 0; i < 32; i++) {
        EXPECT_EQ((int)world.c64[0x1000 + i], 0xA0 + i);
    }
    EXPECT_EQ((int)world.c64[0x1020], 0);
    const uint8_t *h = player_header();
    EXPECT_EQ(hex(h + 0x08, 2), std::string("00 10")); // load address, little endian
    EXPECT_EQ(hex(h + 0x7E, 2), std::string("20 10")); // load end
    EXPECT_EQ(hex(h + 0x06, 2), std::string("7C 00")); // data offset
}

TEST(SidPlayer, gets_a_load_address_from_the_header_where_it_reads_it)
{
    // With the load address in the header, the bytes at +7C are the start of the C64 data,
    // which is loaded as it is. The header of the player has the offsets of author and
    // released there.
    setup();
    Sid file(2);
    file.data(0x1000, 32, false);
    file.b[0x7C] = 0x4C; // JMP $10C0
    file.b[0x7D] = 0xC0;
    file.b[0x7E] = 0x10;
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(hex(&world.c64[0x1000], 3), std::string("4C C0 10"));
    for (int i = 3; i < 32; i++) {
        EXPECT_EQ((int)world.c64[0x1000 + i], 0xA0 + i);
    }
    const uint8_t *h = player_header();
    EXPECT_EQ(hex(h + 0x08, 2), std::string("00 10"));
    EXPECT_EQ(hex(h + 0x7C, 4), std::string("1A 20 20 10"));
}

TEST(SidPlayer, refuses_a_file_without_c64_data)
{
    // the file ends at the data offset, or right after the load address in front of the data
    setup();
    Sid header_only(2), address_only(2);
    header_only.data(0x1000, 0, false);
    address_only.data(0x1000, 0);
    EXPECT_EQ(play(header_only), SSRET_ERROR_IN_FILE_FORMAT);
    EXPECT_EQ(play(address_only), SSRET_ERROR_IN_FILE_FORMAT);
    EXPECT_FALSE(started(&sid_cart));
}

TEST(SidPlayer, gets_data_offset_7c_for_a_longer_header)
{
    setup();
    Sid file(2);
    file.put16(0x06, 0x7E);
    file.b.push_back(0xDE); // +7C and +7D: not part of the header nor of the data
    file.b.push_back(0xAD);
    file.data(0x2000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(hex(&world.c64[0x2000], 2), std::string("A0 A1"));
    const uint8_t *h = player_header();
    EXPECT_EQ(hex(h + 0x06, 2), std::string("7C 00"));
    EXPECT_EQ(hex(h + 0x08, 2), std::string("00 20"));
    EXPECT_EQ(hex(h + 0x7E, 2), std::string("10 20"));
}

TEST(SidPlayer, plays_a_v1_file_with_junk_after_the_strings_on_the_sid_player)
{
    setup();
    Sid file(1);
    file.put16(0x06, 0x7C);
    const uint8_t junk[6] = { 0xFF, 0xFF, 0x12, 0x34, 0x56, 0x78 };
    file.b.insert(file.b.end(), junk, junk + 6);
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_TRUE(started(&sid_cart));
    const uint8_t *h = player_header();
    EXPECT_EQ(hex(h + 0x04, 2), std::string("02 00"));           // version 2
    EXPECT_EQ(hex(h + 0x76, 6), std::string("00 00 00 00 00 00")); // flags, free pages, SIDs
    EXPECT_EQ(hex(&world.c64[0x1000], 2), std::string("A0 A1"));
}

TEST(SidPlayer, gets_the_load_and_end_address_for_a_v1_file_whose_data_covers_7c_7f)
{
    // with data offset $76, +7C-+7F of a v1 file are C64 data; the player gets the effective
    // load address at +08 and the end address at +7E, with or without the load address in the
    // header
    for (int prefix = 0; prefix < 2; prefix++) {
        setup();
        Sid file(1);
        file.data(0x1000, 16, prefix == 1);
        EXPECT_EQ(play(file), SSRET_OK);
        EXPECT_TRUE(started(&sid_cart));
        const uint8_t *h = player_header();
        EXPECT_EQ(hex(h + 0x06, 2), std::string("7C 00"));
        EXPECT_EQ(hex(h + 0x08, 2), std::string("00 10"));
        EXPECT_EQ(hex(h + 0x7E, 2), std::string("10 10"));
        EXPECT_EQ(hex(&world.c64[0x1000], 2), std::string("A0 A1"));
    }
}

TEST(SidPlayer, gets_the_sids_of_a_v5_tune_in_the_v3_v4_layout)
{
    setup();
    world.pause_mode = SID_PAUSE_MIXER;
    Sid file(5);
    file.flags(0x0020); // 8580, standard panning
    file.b[0x7A] = 0x04; // 4 SIDs, configuration 0
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    const uint8_t *h = player_header();
    EXPECT_EQ(hex(h + 0x04, 2), std::string("05 00"));
    EXPECT_EQ(hex(h + 0x7A, 2), std::string("42 44"));     // SID 2 and 3
    EXPECT_EQ(hex(h + 0x76, 2), std::string("02 A0"));     // the models of SID 1, 2 and 3: 8580

    // all four for the player, at $B200 of the cartridge
    const uint8_t *info = &world.cart_rom[SID_INFO_OFFSET];
    EXPECT_EQ((int)info[0], SID_INFO_VERSION);
    EXPECT_EQ((int)info[1], 4);
    EXPECT_EQ((int)info[SID_INFO_PAUSE], SID_PAUSE_MIXER);
    EXPECT_EQ(hex(info + SID_INFO_ADDRESSES, 5), std::string("40 42 44 46 00"));

    EXPECT_EQ(world.autoconfig_calls, 1);
    EXPECT_EQ(world.autoconfig_count, 4);
    EXPECT_FALSE(world.autoconfig_fm);
    const char *pan = "LRLR";
    for (int i = 0; i < 4; i++) {
        EXPECT_EQ((int)world.autoconfig_requests[i].baseAddress, 0x40 + 2 * i);
        EXPECT_EQ((int)world.autoconfig_requests[i].sidType, 2);
        EXPECT_EQ((int)"-LCR"[world.autoconfig_requests[i].panning & 3], (int)pan[i]);
    }
}

TEST(SidPlayer, gets_the_v4_sids_with_their_models)
{
    setup();
    Sid file(4);
    file.flags(0x0210); // SID 1: 6581, SID 2: unknown, SID 3: 8580
    file.b[0x7A] = 0x42;
    file.b[0x7B] = 0x50;
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    const uint8_t *h = player_header();
    EXPECT_EQ(hex(h + 0x7A, 2), std::string("42 50"));
    EXPECT_EQ(hex(h + 0x76, 2), std::string("02 10"));
    // an unknown model is the model of SID 1 for the configuration
    EXPECT_EQ(world.autoconfig_count, 3);
    EXPECT_EQ((int)world.autoconfig_requests[0].sidType, 1);
    EXPECT_EQ((int)world.autoconfig_requests[1].sidType, 1);
    EXPECT_EQ((int)world.autoconfig_requests[2].sidType, 2);
    EXPECT_EQ((int)world.autoconfig_requests[0].panning, SID_PAN_NONE);
}

TEST(SidPlayer, an_unknown_model_accepts_any_sid)
{
    setup();
    Sid file(2);
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(world.autoconfig_count, 1);
    EXPECT_EQ((int)world.autoconfig_requests[0].sidType, 3);
}

TEST(SidPlayer, gets_no_second_sid_of_an_invalid_v3_address)
{
    setup();
    Sid file(3);
    file.flags(0x0080);
    file.b[0x7A] = 0x43;
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    const uint8_t *h = player_header();
    EXPECT_EQ(hex(h + 0x7A, 2), std::string("00 00"));
    EXPECT_EQ(hex(h + 0x76, 2), std::string("00 00"));
    EXPECT_EQ(world.autoconfig_count, 1);
}

TEST(SidPlayer, tells_the_configuration_about_the_fm_opl_chip)
{
    setup();
    world.pause_mode = SID_PAUSE_MIXER | SID_PAUSE_FM;
    Sid file(5);
    file.flags(0x0800);
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_TRUE(world.autoconfig_fm);
    EXPECT_TRUE(world.pause_mode_fm);
    EXPECT_EQ((int)world.cart_rom[SID_INFO_OFFSET + SID_INFO_PAUSE], SID_PAUSE_MIXER | SID_PAUSE_FM);
    EXPECT_EQ(hex(player_header() + 0x76, 2), std::string("08 00")); // the player mutes the FM chip itself
}

TEST(SidPlayer, refuses_an_invalid_v5_multi_sid_configuration)
{
    setup();
    Sid file(5);
    file.flags(0x0800);
    file.b[0x7A] = 0x36; // the sixth SID at $DF00, in the FM OPL range
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_ERROR_IN_FILE_FORMAT);
    EXPECT_TRUE(world.commands.empty());
}

TEST(SidPlayer, names_each_chip_once_in_the_sid_information)
{
    setup();
    world.chip_names.push_back("ULTISID 8580");
    world.chip_names.push_back("ULTISID 8580");
    world.chip_names.push_back("ARMSID 6581");
    Sid file(4);
    file.b[0x7A] = 0x42;
    file.b[0x7B] = 0x44;
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    const uint8_t *info = &world.cart_rom[SID_INFO_OFFSET];
    EXPECT_EQ(hex(info + SID_INFO_ADDRESSES, 3), std::string("40 42 44"));
    EXPECT_EQ(hex(info + SID_INFO_CHIPS, 3), std::string("00 00 01"));
    EXPECT_EQ(std::string((const char *)info + SID_INFO_RECORDS), std::string("ULTISID 8580"));
    EXPECT_EQ(std::string((const char *)info + SID_INFO_RECORDS + SID_INFO_RECORD_SIZE), std::string("ARMSID 6581"));
}

TEST(SidPlayer, an_empty_name_lets_the_player_detect_the_model)
{
    setup();
    Sid file(3);
    file.b[0x7A] = 0x42;
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    const uint8_t *info = &world.cart_rom[SID_INFO_OFFSET];
    EXPECT_EQ((int)info[1], 2);
    EXPECT_EQ(hex(info + SID_INFO_CHIPS, 2), std::string("00 00"));
    EXPECT_EQ((int)info[SID_INFO_RECORDS], 0);
    EXPECT_EQ((int)info[SID_INFO_PAUSE], 0);
}

TEST(SidPlayer, writes_the_song_to_play_into_the_header)
{
    setup();
    Sid file(2);
    file.songs(3);
    file.put16(0x10, 2);
    file.data(0x1000, 16);
    FileTypeSID sid("t.sid", "t.ssl", false);
    EXPECT_EQ(play(sid, file, NULL, 3), SSRET_OK);
    EXPECT_EQ(hex(player_header() + 0x10, 2), std::string("02 00")); // song 3, from 0
    setup();
    EXPECT_EQ(play(sid, file), SSRET_OK);
    EXPECT_EQ(hex(player_header() + 0x10, 2), std::string("01 00")); // the start song
}

TEST(SidPlayer, refuses_a_tune_that_wraps_around_ffff)
{
    setup();
    Sid fits(2), wraps(2);
    fits.data(0xFFF0, 0x10);
    wraps.data(0xFFF0, 0x11);
    EXPECT_EQ(play(fits), SSRET_OK);
    setup();
    EXPECT_EQ(play(wraps), SSRET_SID_ROLLOVER);
}

const SubsysResultCode_e NO_ROOM = SSRET_SID_NO_ROOM_FOR_PLAYER;

TEST(SidPlayer, refuses_a_tune_that_leaves_no_two_free_pages_for_the_player)
{
    // the player needs two pages at $0400-$9FFF or $C000-$CFFF outside the tune
    struct Case { uint16_t load; size_t length; uint8_t start_page; SubsysResultCode_e result; };
    const Case cases[] = {
        { 0x0400, 0xCA00, 0x00, SSRET_OK },            // $0400-$CDFF: $CE00-$CFFF is free
        { 0x0400, 0xCB00, 0x00, NO_ROOM },             // $0400-$CEFF: only $CF00
        { 0x0600, 0xFA00, 0x00, SSRET_OK },            // $0600-$FFFF: $0400-$05FF is free
        { 0x0500, 0xFB00, 0x00, NO_ROOM },             // $0500-$FFFF: only $0400
        { 0x0400, 0xCB00, 0xFF, NO_ROOM },             // no free page, also by the load range
        { 0x0400, 0xCA00, 0xFF, SSRET_OK },
    };
    for (const Case &k : cases) {
        setup();
        Sid file(2);
        file.b[0x78] = k.start_page;
        file.data(k.load, k.length);
        EXPECT_EQ(play(file), k.result);
        EXPECT_EQ(started(&sid_cart), k.result == SSRET_OK);
    }
}

TEST(SidPlayer, the_free_page_range_is_cut_down_to_the_ram_of_the_player)
{
    // the player goes inside the range, at its start when nothing else fits: it must be RAM
    // that stays visible with the ROMs and I/O banked in
    struct Case { uint8_t start_page, page_length; const char *sent; SubsysResultCode_e result; };
    const Case cases[] = {
        { 0x20, 0x40, "20 40", SSRET_OK },             // $2000-$5FFF as it is
        { 0x2C, 0xA4, "2C 74", SSRET_OK },             // $2C00-$CFFF: BASIC ROM at $A000, $2C00-$9FFF stays
        { 0xBE, 0x08, "C0 06", SSRET_OK },             // $BE00-$C5FF: $C000-$C5FF
        { 0x90, 0x60, "90 10", SSRET_OK },             // $9000-$EFFF: the part before the ROM is larger
        { 0xE0, 0x20, "", NO_ROOM },                   // only KERNAL ROM
        { 0x9F, 0x04, "", NO_ROOM },                   // one page of RAM, then BASIC ROM
    };
    for (const Case &k : cases) {
        setup();
        Sid file(2);
        file.b[0x78] = k.start_page;
        file.b[0x79] = k.page_length;
        file.data(0x1000, 16);
        EXPECT_EQ(play(file), k.result);
        if (k.result == SSRET_OK) {
            EXPECT_EQ(hex(player_header() + 0x78, 2), std::string(k.sent));
        }
    }
}

TEST(SidPlayer, never_refuses_an_rsid_tune_that_follows_the_spec)
{
    // an RSID tune loads from $07E8 or higher, which leaves $0400-$06FF for the player, and its
    // free page range does not overlap $0000-$03FF, ROM or I/O, so cutting it changes nothing
    struct Case { uint16_t flags; uint8_t start_page, page_length; const char *sent; };
    const Case cases[] = {
        { 0x0000, 0x00, 0x00, "00 00" }, // the memory outside the load range is free
        { 0x0000, 0xFF, 0x00, "FF 00" }, // no free page
        { 0x0002, 0x00, 0x00, "00 00" }, // C64 BASIC
        { 0x0002, 0xFF, 0x00, "FF 00" },
        { 0x0000, 0x04, 0x04, "04 04" }, // $0400-$07FF
        { 0x0000, 0xC0, 0x10, "C0 10" }, // $C000-$CFFF
    };
    for (const Case &k : cases) {
        setup();
        Sid file(2, "RSID");
        file.flags(k.flags);
        file.b[0x78] = k.start_page;
        file.b[0x79] = k.page_length;
        file.data(0x07E8, 0x10000 - 0x07E8); // $07E8-$FFFF
        EXPECT_EQ(play(file), SSRET_OK);
        EXPECT_TRUE(started(&sid_cart));
        EXPECT_EQ(hex(player_header() + 0x78, 2), std::string(k.sent));
    }
}

TEST(SidPlayer, tells_the_user_why_a_tune_without_room_for_the_player_does_not_start)
{
    setup();
    Sid file(2);
    file.data(0x0400, 0xCB00); // $0400-$CEFF
    UserInterface ui;
    FileTypeSID sid("t.sid", "t.ssl", false);
    EXPECT_EQ(play(sid, file, &ui), NO_ROOM);
    EXPECT_EQ(world.popups.size(), size_t(1));
    if (!world.popups.empty()) {
        EXPECT_EQ(world.popups[0], std::string("SID tune leaves no room for player"));
        EXPECT_TRUE(world.popups[0].length() <= 38); // the popup is 40 columns wide, borders included
    }
    EXPECT_FALSE(started(&sid_cart));
}

TEST(SidPlayer, refuses_a_tune_that_leaves_no_room_for_the_header)
{
    // the header goes to $0340, or to $FF70 for a tune that loads below $03C0
    struct Case { uint16_t load; size_t length; SubsysResultCode_e result; };
    const Case cases[] = {
        { 0x0200, 0xFD00, SSRET_OK }, // $0200-$FEFF: at $FF70
        { 0x0200, 0xFE00, NO_ROOM },  // $0200-$FFFF
        { 0x03C0, 0xFC40, SSRET_OK }, // $03C0-$FFFF: $0340
    };
    for (const Case &k : cases) {
        setup();
        Sid file(2);
        file.b[0x78] = 0x10; // a free page range keeps the player out of the way
        file.b[0x79] = 0x10;
        file.data(k.load, k.length);
        EXPECT_EQ(play(file), k.result);
    }
}

TEST(SidPlayer, resets_the_cartridge_when_it_does_not_answer)
{
    setup();
    world.cart_answers = false;
    Sid file(2);
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_TRUE(std::find(world.commands.begin(), world.commands.end(), "init cartridge") != world.commands.end());
    EXPECT_EQ(world.autoconfig_calls, 0);
    EXPECT_EQ(world.commands.back(), std::string("tune stopped")); // the drives are heard again
}

std::string joined(const std::vector<std::string> &list)
{
    std::string s;
    for (const std::string &item : list) {
        s += (s.empty() ? "" : ", ") + item;
    }
    return s;
}

TEST(SidPlayer, tells_that_the_tune_starts_before_the_reset_and_plays_after_the_handshake)
{
    // so that an Ultimate 64 keeps the drives quiet from the reset that starts the player,
    // which they react to, until the reset that ends the tune
    setup();
    Sid file(2);
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(joined(world.commands), std::string("tune starting, stop, start, tune playing"));
    EXPECT_EQ(world.autoconfig_calls, 1); // after the handshake, with the tune playing
}

TEST(SidPlayer, plays_mus_data_in_a_sid_file_on_the_mus_player)
{
    setup();
    Sid file(2);
    file.flags(0x0001);
    file.data(0x0000, 16); // the load address of MUS data is ignored, it is loaded at $1000
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_TRUE(started(&mus_cart));
    EXPECT_EQ(hex(&world.c64[0x1000], 2), std::string("A0 A1"));
    EXPECT_EQ(hex(player_header() + 0x08, 2), std::string("00 10"));
    expect_player_fields(player_header(), "NAME", "", ""); // the MUS player shows the title
}

TEST(SidPlayer, a_mus_file_gets_its_file_name_as_title)
{
    setup();
    std::vector<uint8_t> mus = { 0x00, 0x10 }; // the load address, ignored
    for (int i = 0; i < 16; i++) {
        mus.push_back(uint8_t(0xA0 + i));
    }
    world.files["My_Long_Mus_File_Name_Of_More_Than_32.mus"] = mus;
    FileTypeSID sid("My_Long_Mus_File_Name_Of_More_Than_32.mus", "t.ssl", true);
    SubsysCommand cmd(NULL, -1, SIDFILE_PLAY_MAIN, 0);
    EXPECT_EQ(sid.execute(&cmd), SSRET_OK);
    EXPECT_TRUE(started(&mus_cart));
    expect_player_fields(player_header(), "My Long Mus File Name Of More Than 32", "", "");
}

// ==== song lengths =========================================================================

namespace {

std::vector<uint8_t> v5_song_lengths(const char *bcd)
{
    std::vector<uint8_t> t;
    for (const char *p = bcd; *p; p += (p[2] ? 3 : 2)) {
        t.push_back((uint8_t)strtol(std::string(p, 2).c_str(), NULL, 16));
    }
    return t;
}

} // namespace

TEST(SidSongLengths, the_v5_table_is_not_loaded_and_comes_first)
{
    setup();
    world.files["t.ssl"] = v5_song_lengths("09 59 09 59 09 59");
    Sid file(5);
    file.songs(3);
    file.flags(0x0400);
    file.data(0x1000, 16);
    file.append(v5_song_lengths("02 44 05 54 01 16 08 10 00 00 00 00"));
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(hex(&world.c64[0x100E], 4), std::string("AE AF 00 00")); // the table is not C64 data
    EXPECT_EQ(hex(player_header() + 0x7E, 2), std::string("10 10"));    // the end of the C64 data
    // the default song length for 0:00
    EXPECT_EQ(hex(sid_rom_area + SONG_LENGTHS, 6), std::string("02 45 01 17 05 00"));
}

TEST(SidSongLengths, refuses_a_v5_file_too_short_for_its_table)
{
    setup();
    Sid file(5);
    file.songs(8);
    file.flags(0x0400);
    file.data(0x1000, 16); // 18 bytes after the header, the table needs 32
    EXPECT_EQ(play(file), SSRET_ERROR_IN_FILE_FORMAT);
    EXPECT_TRUE(world.commands.empty());
}

TEST(SidSongLengths, are_read_from_the_ssl_file_without_a_table)
{
    setup();
    world.files["t.ssl"] = v5_song_lengths("03 21 00 00 99 99");
    Sid file(5);
    file.songs(3);
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(hex(sid_rom_area + SONG_LENGTHS, 6), std::string("03 21 05 00 05 00")); // 99:99 is invalid
}

TEST(SidSongLengths, a_v2_header_can_hold_the_length_of_the_start_song)
{
    // the song length of hacked v2 files: seconds at +7A, minutes at +7B
    setup();
    Sid file(2);
    file.songs(3);
    file.put16(0x10, 2);
    file.b[0x7A] = 0x30;
    file.b[0x7B] = 0x02;
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(hex(sid_rom_area + SONG_LENGTHS, 6), std::string("05 00 02 30 05 00"));
    EXPECT_EQ(hex(player_header() + 0x7A, 2), std::string("00 00")); // reserved in v2
}

// ==== asking the user ======================================================================

namespace {

std::string four_sid_tune_popup(int available, int with_ultisids, int answer, bool *force)
{
    setup();
    world.check_available = available;
    world.check_with_ultisids = with_ultisids;
    world.popup_answer = answer;
    Sid file(5);
    file.b[0x7A] = 0x04;
    file.data(0x1000, 16);
    UserInterface ui;
    FileTypeSID sid("t.sid", "t.ssl", false);
    EXPECT_EQ(play(sid, file, &ui), SSRET_OK);
    *force = world.autoconfig_force;
    return world.popups.empty() ? "" : world.popups[0];
}

} // namespace

TEST(SidConfigCheck, asks_to_use_the_ultisids_when_they_play_more)
{
    bool force;
    std::string popup = four_sid_tune_popup(2, 4, BUTTON_YES, &force);
    EXPECT_EQ(popup, std::string("This tune needs 4 SID chips.\nThe sockets can play 2.\nUse UltiSID for this tune?"));
    EXPECT_TRUE(force);
    popup = four_sid_tune_popup(2, 3, BUTTON_NO, &force);
    EXPECT_EQ(popup, std::string("This tune needs 4 SID chips.\nThe sockets can play 2.\n"
                                 "With UltiSID, 3 can be played.\nUse UltiSID for this tune?"));
    EXPECT_FALSE(force);
}

TEST(SidConfigCheck, warns_when_not_all_sids_can_be_configured)
{
    bool force;
    std::string popup = four_sid_tune_popup(3, 3, BUTTON_YES, &force);
    EXPECT_EQ(popup, std::string("This tune needs 4 SID chips.\nOnly 3 can be configured."));
    EXPECT_FALSE(force);
}

TEST(SidConfigCheck, says_nothing_when_all_sids_can_be_configured)
{
    bool force;
    EXPECT_EQ(four_sid_tune_popup(-1, -1, BUTTON_YES, &force), std::string(""));
    EXPECT_FALSE(force);
}

TEST(SidConfigCheck, keeps_the_setting_without_a_user_interface)
{
    setup();
    world.check_available = 2;
    world.check_with_ultisids = 4;
    world.popup_answer = BUTTON_YES;
    Sid file(5);
    file.b[0x7A] = 0x04;
    file.data(0x1000, 16);
    EXPECT_EQ(play(file), SSRET_OK);
    EXPECT_EQ(world.check_calls, 1);
    EXPECT_TRUE(world.popups.empty());
    EXPECT_FALSE(world.autoconfig_force);
}

// ==== the browser ==========================================================================

TEST(SidBrowser, offers_to_play_each_song)
{
    setup();
    Sid file(2);
    file.songs(3);
    file.data(0x1000, 16);
    world.files["t.sid"] = file.b;
    BrowsableDirEntry node("t.sid", "SID");
    FileTypeSID sid(&node);
    IndexedList<Action *> list;
    EXPECT_EQ(sid.fetch_context_items(list), 5);
    EXPECT_EQ(list.items.size(), (size_t)5);
    for (size_t i = 0; i < list.items.size(); i++) {
        delete list.items[i];
    }
}

TEST(SidBrowser, offers_nothing_for_an_invalid_header)
{
    setup();
    Sid file(5);
    file.b[0x7A] = 0x72; // reserved configuration
    file.data(0x1000, 16);
    world.files["t.sid"] = file.b;
    BrowsableDirEntry node("t.sid", "SID");
    FileTypeSID sid(&node);
    IndexedList<Action *> list;
    EXPECT_EQ(sid.fetch_context_items(list), 0);
    EXPECT_TRUE(list.items.empty());
}

TEST(SidBrowser, show_info_lists_all_sid_chips)
{
    setup();
    Sid file(5);
    file.b[0x7A] = 0x04;
    file.data(0x1000, 16);
    world.files["t.sid"] = file.b;
    BrowsableDirEntry node("t.sid", "SID");
    FileTypeSID sid(&node);
    IndexedList<Action *> list;
    EXPECT_EQ(sid.fetch_context_items(list), 2);
    for (size_t i = 0; i < list.items.size(); i++) {
        delete list.items[i];
    }
    UserInterface ui;
    SubsysCommand cmd(&ui, -1, SIDFILE_SHOW_INFO, 0);
    EXPECT_EQ(sid.execute(&cmd), SSRET_OK);
    EXPECT_TRUE(world.editor.find("SID chips: 4\n$D400 $D420 $D440 $D460\n") != std::string::npos);
}

namespace {

// what Show Info shows for a file, which the browser has read
std::string show_info(const std::vector<uint8_t> &content, const char *name = "t.sid", const char *extension = "SID")
{
    world.files[name] = content;
    BrowsableDirEntry node(name, extension);
    FileTypeSID sid(&node);
    IndexedList<Action *> list;
    sid.fetch_context_items(list);
    for (size_t i = 0; i < list.items.size(); i++) {
        delete list.items[i];
    }
    UserInterface ui;
    SubsysCommand cmd(&ui, -1, SIDFILE_SHOW_INFO, 0);
    sid.execute(&cmd);
    return world.editor;
}

void speed(Sid &file, uint32_t value)
{
    file.put16(0x12, value >> 16);
    file.put16(0x14, value & 0xFFFF);
}

const std::string FIELDS = "NAME\nAUTHOR\n2026 RELEASED\n";

} // namespace

TEST(SidInfo, shows_the_header_and_where_the_tune_loads)
{
    setup();
    Sid file(2);
    file.songs(3);
    file.put16(0x10, 2);
    file.put16(0x0A, 0x1000);
    file.put16(0x0C, 0x1003);
    file.flags(0x0014); // PAL, 6581
    file.b[0x78] = 0x04;
    file.b[0x79] = 0x04;
    file.data(0x1000, 16);
    EXPECT_EQ(show_info(file.b), FIELDS +
              "\nFormat: PSID V2\nClock: PAL\nSID model: 6581\n"
              "\nLoad: $1000-$100F (16 bytes)\nInit: $1000\nPlay: $1003\nFree pages: $0400-$07FF\n"
              "\nNumber of songs: 3\nDefault song: 2\nSpeed: VBI\n");
}

TEST(SidInfo, a_v1_file_with_the_load_address_in_its_header)
{
    // init 0 is the load address, play 0 means that init installs an interrupt; a v1 header
    // has no flags and no free pages
    setup();
    Sid file(1);
    file.data(0x2000, 0x100, false);
    EXPECT_EQ(show_info(file.b), FIELDS +
              "\nFormat: PSID V1\nClock: unknown\nSID model: unknown\n"
              "\nLoad: $2000-$20FF (256 bytes)\nInit: $2000\nPlay: set up by init\n"
              "\nNumber of songs: 1\nDefault song: 1\nSpeed: VBI\n");
}

TEST(SidInfo, an_rsid_basic_tune_has_no_init_address_and_no_speed)
{
    setup();
    Sid file(2, "RSID");
    file.flags(0x002A); // C64 BASIC, NTSC, 8580
    file.b[0x78] = 0xFF;
    file.data(0x0801, 32);
    EXPECT_EQ(show_info(file.b), FIELDS +
              "\nFormat: RSID V2\nClock: NTSC\nSID model: 8580\n"
              "\nLoad: $0801-$0820 (32 bytes)\nInit: BASIC\nPlay: set up by init\nFree pages: none\n"
              "\nNumber of songs: 1\nDefault song: 1\n");
}

TEST(SidInfo, a_v5_tune_without_its_song_length_table)
{
    setup();
    Sid file(5);
    file.songs(3);
    file.b[0x7A] = 0x04;
    file.flags(0x0C3C); // FM OPL, embedded song lengths, 6581 and 8580, PAL and NTSC
    speed(file, 0x00000002);
    file.data(0x1000, 16);
    file.append(v5_song_lengths("02 44 05 54 01 16 08 10 00 00 00 00"));
    EXPECT_EQ(show_info(file.b), FIELDS +
              "\nFormat: PSID V5\nClock: PAL and NTSC\nSID model: 6581 and 8580\n"
              "SID chips: 4\n$D400 $D420 $D440 $D460\nFM OPL chip: yes\n"
              "\nLoad: $1000-$100F (16 bytes)\nInit: $1000\nPlay: set up by init\nFree pages: outside load range\n"
              "\nNumber of songs: 3\nDefault song: 1\nSpeed: VBI and CIA\nSong lengths: embedded\n");
}

TEST(SidInfo, lists_the_model_of_each_sid_when_they_differ)
{
    setup();
    Sid file(4);
    file.b[0x7A] = 0x42;
    file.b[0x7B] = 0x50;
    file.flags(0x0094); // PAL, SID 1 6581, SID 2 8580, SID 3 unknown
    file.data(0x1000, 16);
    std::string info = show_info(file.b);
    EXPECT_TRUE(info.find("Clock: PAL\nSID chips: 3\n$D400 6581\n$D420 8580\n$D500 unknown\n\n") != std::string::npos);
    EXPECT_TRUE(info.find("SID model") == std::string::npos);
}

TEST(SidInfo, shows_six_sid_addresses_per_line)
{
    setup();
    Sid file(5);
    file.b[0x7A] = 0x0F;
    file.data(0x1000, 16);
    EXPECT_TRUE(show_info(file.b).find("SID chips: 15\n$D400 $D420 $D440 $D460 $D480 $D4A0\n"
                                       "$D4C0 $D4E0 $D500 $D520 $D540 $D560\n$D580 $D5A0 $D5C0\n") != std::string::npos);
}

TEST(SidInfo, the_speed_of_song_32_holds_for_the_songs_after_it)
{
    setup();
    Sid file(2);
    file.songs(40);
    file.data(0x1000, 16);
    speed(file, 0xFFFFFFFF);
    EXPECT_TRUE(show_info(file.b).find("Speed: CIA\n") != std::string::npos);
    speed(file, 0x80000000);
    EXPECT_TRUE(show_info(file.b).find("Speed: VBI and CIA\n") != std::string::npos);
    file.songs(3);
    speed(file, 0xFFFFFFF8); // the bits of songs that the tune doesn't have
    EXPECT_TRUE(show_info(file.b).find("Speed: VBI\n") != std::string::npos);
}

TEST(SidInfo, a_mus_file_loads_at_1000_without_its_load_address)
{
    setup();
    std::vector<uint8_t> mus = { 0x00, 0x20 }; // the load address, ignored
    mus.resize(2 + 100, 0xA0);
    EXPECT_EQ(show_info(mus, "t.mus", "MUS"), std::string("t\n\nLoad: $1000-$1063 (100 bytes)\n\nNumber of songs: 1\nDefault song: 1\n"));
}
