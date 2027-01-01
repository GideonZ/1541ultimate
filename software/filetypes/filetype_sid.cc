#include "filetype_sid.h"
#include "c64.h"
#include "c64_subsys.h"
#include "dump_hex.h"
#include "endianness.h"
#include "filemanager.h"
#include "flash.h"
#include "init_function.h"
#include "menu.h"
#include "sid_config.h"
#include "stream_textlog.h"
#include "userinterface.h"
#include <stdio.h>

extern uint8_t _sidcrt_bin_start[8192];
extern uint8_t _sidcrt_bin_end;
extern uint8_t _muscrt_bin_start[8192];
extern uint8_t _muscrt_bin_end;
extern uint8_t _musplayer_bin_start[8192];
extern uint8_t _musplayer_bin_end;

// tester instance
FactoryRegistrator<BrowsableDirEntry *, FileType *> tester_sid(FileType ::getFileTypeFactory(),
                                                               FileTypeSID ::test_type);

#define SIDFILE_PLAY_MAIN 0x5301
#define SIDFILE_PLAY_TUNE 0x5302
// all codes starting from 0x0000 until 0xFF are execution codes for a specific subtune
#define SIDFILE_PLAY_LAST 0x5402
#define SIDFILE_SHOW_INFO 0x5403

// The players are 8K cartridges: the KERNAL needs the BASIC ROM at $A000 when it starts BASIC.
const int CART_SIZE = 0x2000;
const int SONG_LENGTHS_OFFSET = 0x1E00; // LOCATION_SSL of songlengths.asm
const uint8_t DEFAULT_SONG_LENGTH_MUS = 3; // in minutes
const uint8_t DEFAULT_SONG_LENGTH_SID = 5; // in minutes

const uint32_t magic_psid = 0x44495350; // little endian
const uint32_t magic_rsid = 0x44495352; // little endian

const int METADATA_OFFSET = 0x16;     // start of name, author and released area
const int METADATA_SIZE = 0x60;       // 96 bytes shared by name, author and released
const int METADATA_FIELD_SIZE = 0x20; // fixed field size of the v1-v4 layout

// the header for the player: the offsets of author and released, see writePlayerMetadata
const int PLAYER_AUTHOR_OFFSET = 0x7C;
const int PLAYER_RELEASED_OFFSET = 0x7D;

const uint8_t FLAGS_HI_EMBEDDED_SONG_LENGTHS = 0x04; // v5: flags bit 10, in the high byte of the flags at +76
const int V5_SONG_LENGTH_ENTRY_SIZE = 4;              // BCD MM SS, BCD 0H TU (milliseconds)
const int MAX_SONGS = 256;
const int MAX_HEADER_VERSION = 5;
const int MAX_SID_CHIPS = 15;
const uint16_t FLAGS_FM_OPL = 0x0800; // v5: flags bit 11, $DF00-$DFFF is reserved for the FM OPL chip
const int FLAGS_PANNING_LAYOUT_SHIFT = 6; // v5: flags bits 6-7, the SID Panning Layout
const int FLAGS_PANNING_MODE_SHIFT = 8;   // v5: flags bits 8-9, the SID Panning Mode
const int PANNING_LAYOUT_STANDARD = 0;     // L-R-L-R...
const int PANNING_LAYOUT_LCR = 1;          // L-C-R-L-C-R...
const int PANNING_LAYOUT_CENTER_FIRST = 2; // C...-L-R-L-R...
const int PANNING_LAYOUT_CENTERED = 3;     // C-C-C...
const int PANNING_MODE_DIRECT = 0;         // the layout as is
const int PANNING_MODE_REVERSE = 1;        // the layout mirrored across the stereo field
const int PANNING_MODE_GROUP = 2;          // the SIDs in groups at the same position
const int PANNING_MODE_SPREAD = 3;         // blocks of left, center and right SIDs
const uint32_t SID_HEADER_SIZE_V1 = 0x76;

const uint8_t petscii[59] = {'A', 'A', 'A', 'A', 'A', 'A', 'A', 'a', 'a', 'a', 'a', 'a', 'a', 'a', 'E',
                             'E', 'E', 'E', 'e', 'e', 'e', 'e', 'I', 'I', 'I', 'I', 'i', 'i', 'i', 'i',
                             'O', 'O', 'O', 'O', 'O', 'O', 'o', 'o', 'o', 'o', 'o', 'o', 'U', 'U', 'U',
                             'U', 'u', 'u', 'u', 'u', 'C', 'c', 'N', 'n', 'Y', 'Y', 'y', 'y', 'B'};

const uint8_t ascii[59] = {
    0XC0, 0XC1, 0XC2, 0XC3, 0XC4, 0XC5, 0XC6,            // all A variants
    0XE0, 0XE1, 0XE2, 0XE3, 0XE4, 0XE5, 0XE6,            // all a variants
    0XC8, 0XC9, 0XCA, 0XCB,                              // all E variants
    0XE8, 0XE9, 0XEA, 0XEB,                              // all e variants
    0XCC, 0XCD, 0XCE, 0XCF,                              // all I variants
    0XEC, 0XED, 0XEE, 0XEF,                              // all i variants
    0XD2, 0XD3, 0XD4, 0XD5, 0XD6, 0XD8,                  // all O variants
    0XF2, 0XF3, 0XF4, 0XF5, 0XF6, 0XF8,                  // all o variants
    0XD9, 0XDA, 0XDB, 0XDC,                              // all U variants
    0XF9, 0XFA, 0XFB, 0XFC,                              // all u variants
    0XC7, 0XE7, 0XD1, 0XF1, 0XDD, 0X9F, 0XFD, 0XFF, 0xDF // other chars
};

cart_def sid_cart;
cart_def mus_cart;

#define swap(p) (((p) >> 8) | ((p) << 8))

/*
 * SID file format v5 stores name, author and released as variable length,
 * null-terminated strings in the shared 96-byte area at +16. When the v5 parse
 * does not yield three non-empty fields, the area uses the fixed 32-byte layout
 * of v1-v4 (as required by the spec fallback).
 *
 * output: metadata - the complete fields (null-terminated) when the v5 layout was found
 *         returns true when the v5 layout was found
 */
static bool readV5Metadata(const uint8_t *header, char metadata[3][METADATA_SIZE + 1])
{
    const uint8_t *area = &header[METADATA_OFFSET];
    int field_start[3];
    int field_length[3];
    int pos = 0;

    for (int f = 0; f < 3; f++) {
        if (f > 0) {
            // skip null terminator and padding to locate the next field
            while ((pos < METADATA_SIZE) && (area[pos] == 0)) {
                pos++;
            }
        }
        field_start[f] = pos;
        while ((pos < METADATA_SIZE) && (area[pos] != 0)) {
            pos++;
        }
        field_length[f] = pos - field_start[f];

        if (field_length[f] == 0) {
            return false; // missing or empty field: fall back to the fixed layout
        }
        if ((f < 2) && (pos >= METADATA_SIZE)) {
            return false; // name and author must be null-terminated: fall back
        }
    }

    for (int f = 0; f < 3; f++) {
        memcpy(metadata[f], &area[field_start[f]], field_length[f]);
        metadata[f][field_length[f]] = 0;
    }
    return true;
}

/*
 * Reads name, author and released of the header as null-terminated strings: the variable
 * length strings of v5, otherwise the fixed 32-byte fields at +16, +36 and +56, which have no
 * terminator when they hold 32 characters.
 */
static void readMetadata(const uint8_t *header, int version, char metadata[3][METADATA_SIZE + 1])
{
    if ((version >= 5) && readV5Metadata(header, metadata)) {
        return;
    }
    for (int f = 0; f < 3; f++) {
        const uint8_t *s = &header[METADATA_OFFSET + f * METADATA_FIELD_SIZE];
        int len = 0;
        while ((len < METADATA_FIELD_SIZE) && s[len]) {
            len++;
        }
        memcpy(metadata[f], s, len);
        metadata[f][len] = 0;
    }
}

/*
 * Writes name, author and released into the header for the player: one after another from +16
 * without terminators, followed by nulls up to +76, with the offset of author at +7C and of
 * released at +7D. Every version fits: the v5 strings take at most 94 bytes with their
 * terminators, the fixed fields 96. The player shows up to 32 characters of name and author,
 * and of released, or of the publisher when it splits the year off the released field.
 */
static void writePlayerMetadata(uint8_t *header, const char metadata[3][METADATA_SIZE + 1])
{
    uint8_t *area = &header[METADATA_OFFSET];
    memset(area, 0, METADATA_SIZE);
    int pos = 0;
    for (int f = 0; f < 3; f++) {
        if (f == 1) {
            header[PLAYER_AUTHOR_OFFSET] = uint8_t(METADATA_OFFSET + pos);
        } else if (f == 2) {
            header[PLAYER_RELEASED_OFFSET] = uint8_t(METADATA_OFFSET + pos);
        }
        int len = strlen(metadata[f]);
        if (len > METADATA_SIZE - pos) {
            len = METADATA_SIZE - pos;
        }
        memcpy(&area[pos], metadata[f], len);
        pos += len;
    }
}

// checks a SID address in $Dxx0 notation (xx): even values in $D420-$D7E0 or $DE00-$DFE0
static bool isValidSidAddress(uint8_t address)
{
    return !(address & 1) && (((address >= 0x42) && (address <= 0x7E)) || (address >= 0xE0));
}

/*
 * Generates the SID addresses of a v5 multi-SID configuration (multiSidConfig
 * at +7A and sidAddressConfigStart at +7B).
 *
 * output: addresses - SID #1 at $D400 followed by the addresses of SID #2 and
 *                     up, in $Dxx0 notation (xx)
 * returns the number of SID chips, or -1 when the configuration is invalid:
 *         a reserved configuration, a SID count of 1 or a SID count that
 *         exceeds the number of addresses the configuration can generate
 */
static int getV5SidAddresses(uint8_t multi_sid_config, uint8_t config_start, uint8_t *addresses)
{
    // step sizes per configuration, the single-step configurations use the same step twice
    static const uint16_t steps[7][2] = {{0x020, 0x020}, {0x040, 0x040}, {0x080, 0x080}, {0x100, 0x100},
                                         {0x020, 0x060}, {0x020, 0x0E0}, {0x100, 0x300}};

    addresses[0] = 0x40; // SID #1 is always at $D400
    if (multi_sid_config == 0) {
        return 1; // single SID
    }

    int count = multi_sid_config & 0x0F;
    int config = multi_sid_config >> 4;
    if ((count < 2) || (config > 6)) {
        return -1;
    }

    uint32_t address;
    int step_index;
    if (isValidSidAddress(config_start)) {
        address = 0xD000 | (uint32_t(config_start) << 4);
        step_index = 0; // the first listed step is applied from SID #2 to SID #3
    } else {
        address = 0xD400 + steps[config][0]; // standard start address of SID #2
        step_index = 1;
    }

    for (int i = 1; i < count; i++) {
        if (i > 1) {
            uint32_t next = address + steps[config][step_index];
            step_index ^= 1;
            if ((address <= 0xD7E0) && (next > 0xD7E0)) {
                next += 0xDE00 - 0xD800; // resume at $DE00, preserving the remaining offset of the step
            }
            if (next > 0xDFE0) {
                return -1; // more SID chips specified than the configuration can generate
            }
            address = next;
        }
        addresses[i] = uint8_t(address >> 4);
    }
    return count;
}

// sets the panning of the next count SIDs, returns the index after them
static int addPanning(t_sid_definition *sids, int n, uint8_t panning, int count)
{
    while (count-- > 0) {
        sids[n++].panning = panning;
    }
    return n;
}

/*
 * Sets the panning of each SID of a v5 tune: the SID Panning Layout (flags bits 6-7)
 * arranged by the SID Panning Mode (flags bits 8-9), as specified by the SID file format.
 */
static void setV5Panning(uint16_t flags, int count, t_sid_definition *sids)
{
    const uint8_t L = SID_PAN_LEFT, C = SID_PAN_CENTER, R = SID_PAN_RIGHT;
    int layout = (flags >> FLAGS_PANNING_LAYOUT_SHIFT) & 3;
    int mode = (flags >> FLAGS_PANNING_MODE_SHIFT) & 3;
    bool blocks = (mode == PANNING_MODE_GROUP) || (mode == PANNING_MODE_SPREAD);
    int sides = count / 3; // the SIDs at the left and at the right for L/C/R and center first
    int n = 0;

    if ((count == 1) || (layout == PANNING_LAYOUT_CENTERED)) {
        addPanning(sids, 0, C, count);
    } else if ((layout == PANNING_LAYOUT_LCR) && blocks) {
        // blocks of left, center and right SIDs, the group mode uses 2 groups from 10 SIDs on
        for (int group, first = 0; first < count; first += group) {
            group = ((mode == PANNING_MODE_GROUP) && (count >= 10) && !first) ? 6 : count - first;
            int s = (mode == PANNING_MODE_GROUP) ? (group + 1) / 3 : group / 3;
            n = addPanning(sids, n, L, s);
            n = addPanning(sids, n, C, group - 2 * s);
            n = addPanning(sids, n, R, s);
        }
    } else if ((layout == PANNING_LAYOUT_CENTER_FIRST) && blocks) {
        // the centered SIDs, then blocks of left and right SIDs: one for the spread mode, for the
        // group mode a first block of 3 when the number is odd, then blocks of 2
        n = addPanning(sids, 0, C, count - 2 * sides);
        int block = ((mode == PANNING_MODE_SPREAD) || (sides <= 3)) ? sides : (sides & 1) ? 3 : 2;
        for (int left = sides; left > 0; left -= block, block = 2) {
            n = addPanning(sids, n, L, block);
            n = addPanning(sids, n, R, block);
        }
    } else {
        // alternating left and right (in blocks for the group and spread modes of the standard
        // layout), or left, center and right; the reverse mode swaps left and right and puts
        // the centered SIDs of center first at the end
        bool reverse = (mode == PANNING_MODE_REVERSE);
        int centered = (layout == PANNING_LAYOUT_CENTER_FIRST) ? count - 2 * sides : 0;
        int block = (mode == PANNING_MODE_SPREAD) ? (count + 1) / 2 : ((mode == PANNING_MODE_GROUP) && (count > 2)) ? 2 : 1;
        if (!reverse) {
            n = addPanning(sids, 0, C, centered);
        }
        for (int i = 0; i < count - centered; i++) {
            uint8_t p = (layout == PANNING_LAYOUT_LCR) ? ((i % 3 == 0) ? L : (i % 3 == 1) ? C : R) : ((i / block) & 1) ? R : L;
            sids[n++].panning = !reverse ? p : (p == L) ? R : (p == R) ? L : C;
        }
        if (reverse) {
            addPanning(sids, n, C, centered);
        }
    }
}

/*
 * Determines the SID chips that the tune needs from the SID header: SID #1 at
 * $D400 and the additional SID chips of v3/v4 (+7A/+7B) or v5 (multiSidConfig).
 * Invalid v3/v4 addresses mean that the SID chip is not used.
 *
 * output: sids - per SID chip the address in $Dxx0 notation (xx) and the SID
 *                model from the header flags (0 = unknown, 1 = 6581, 2 = 8580,
 *                3 = 6581 and 8580), and for v5 the panning (SID_PAN_NONE before v5)
 * returns the number of SID chips (1-15), or -1 when the v5 multi-SID
 *         configuration is invalid
 */
static int getSidConfig(const uint8_t *header, int version, t_sid_definition *sids)
{
    uint16_t flags = (uint16_t(header[0x76]) << 8) | header[0x77];
    uint8_t sid1_model = (version >= 2) ? ((flags >> 4) & 3) : 0;
    int count = 1;

    sids[0].baseAddress = 0x40;
    sids[0].sidType = sid1_model;
    sids[0].panning = SID_PAN_NONE;

    if (version == 5) {
        // +7A/+7B are the multi-SID configuration and the SID address configuration start
        uint8_t addresses[MAX_SID_CHIPS];
        count = getV5SidAddresses(header[0x7A], header[0x7B], addresses);
        if (count < 0) {
            return -1;
        }
        for (int i = 0; i < count; i++) {
            if ((flags & FLAGS_FM_OPL) && (addresses[i] >= 0xF0)) {
                return -1; // a SID chip within the FM OPL range $DF00-$DFFF is an invalid configuration
            }
            sids[i].baseAddress = addresses[i];
            sids[i].sidType = sid1_model; // v5: all SID chips use the SID model of SID #1
        }
        setV5Panning(flags, count, sids);
        return count;
    }

    // v3/v4: +7A is the address of SID #2 and +7B (v4 only) the address of SID #3
    if (((version == 3) || (version == 4)) && isValidSidAddress(header[0x7A])) {
        sids[count].baseAddress = header[0x7A];
        sids[count].sidType = (flags >> 6) & 3;
        sids[count].panning = SID_PAN_NONE;
        count++;
    }
    if ((version == 4) && isValidSidAddress(header[0x7B]) && (header[0x7B] != header[0x7A])) {
        sids[count].baseAddress = header[0x7B];
        sids[count].sidType = (flags >> 8) & 3;
        sids[count].panning = SID_PAN_NONE;
        count++;
    }
    return count;
}

// The RAM that the code of the SID player can run in: the CPU sees it also with the BASIC and
// KERNAL ROM and I/O banked in, $0400-$9FFF and $C000-$CFFF.
static bool isPlayerPage(int page)
{
    return ((page >= 0x04) && (page < 0xA0)) || ((page >= 0xC0) && (page < 0xD0));
}

// Checks the free pages for the player, which needs two pages for its code, where the player
// cartridge looks for them (calculateLocations in sidcrt.asm):
// - in the free page range of the header (startPage +78, pageLength +79, from 2 pages). The
//   player goes inside it, at its start when nothing else fits, also when that is in ROM or
//   I/O, so the range is cut down to its largest part in the RAM of the player;
// - otherwise outside the load range [start, end). The variables of a BASIC tune don't change
//   that: a tune that ends below $CE00 leaves $CE00-$CFFF free.
// Returns false when there is no room for the player.
static bool checkPlayerPages(uint8_t *header, int start, int end)
{
    int base = header[0x78];
    int length = header[0x79];

    if ((base != 0x00) && (base != 0xFF) && (length >= 2)) {
        int best = 0;
        int best_length = 0;
        for (int page = base; page < base + length; ) {
            int run = page;
            while ((run < base + length) && isPlayerPage(run)) {
                run++;
            }
            if (run - page > best_length) {
                best = page;
                best_length = run - page;
            }
            page = run + 1;
        }
        if (best_length < 2) {
            return false;
        }
        header[0x78] = uint8_t(best);
        header[0x79] = uint8_t(best_length);
        return true;
    }

    int first = start >> 8;
    int last = (end > start) ? ((end - 1) >> 8) : first - 1;
    for (int page = 0x04; page < 0xCF; page++) {
        bool free = (page + 1 < first) || (page > last);
        if (free && isPlayerPage(page) && isPlayerPage(page + 1)) {
            return true;
        }
    }
    return false;
}

static bool isBcd(uint8_t b) { return ((b >> 4) <= 9) && ((b & 0x0F) <= 9); }

static int bcdToBin(uint8_t b) { return (b >> 4) * 10 + (b & 0x0F); }

static uint8_t binToBcd(int v) { return uint8_t(((v / 10) << 4) | (v % 10)); }

/*
 * Converts one v5 song length entry (BCD minutes, BCD seconds, BCD milliseconds
 * as a big-endian word) into the SSL format (BCD minutes, BCD seconds). The
 * number of seconds is rounded up when the milliseconds are 500 or more, and
 * songs longer than 0 but shorter than 1 second are set to 1 second.
 * Invalid entries are written as 0:00, which selects the default song length.
 */
static void convertV5SongLength(const uint8_t *entry, uint8_t *ssl)
{
    ssl[0] = 0;
    ssl[1] = 0;

    if (!isBcd(entry[0]) || !isBcd(entry[1]) || (entry[1] > 0x59) || (entry[2] > 0x09) || !isBcd(entry[3])) {
        return;
    }

    int minutes = bcdToBin(entry[0]);
    int seconds = bcdToBin(entry[1]);
    int milliseconds = entry[2] * 100 + bcdToBin(entry[3]);

    if ((milliseconds >= 500) || ((minutes == 0) && (seconds == 0) && (milliseconds > 0))) {
        // round up at 500 ms, and play songs shorter than 1 second for 1 second,
        // since 0:00 selects the default song length
        seconds++;
        if (seconds == 60) {
            seconds = 0;
            minutes++;
            if (minutes > 99) { // 99:59 is the maximum that fits
                minutes = 99;
                seconds = 59;
            }
        }
    }
    ssl[0] = binToBcd(minutes);
    ssl[1] = binToBcd(seconds);
}

static void initSidCart(void *object, void *param)
{
    int size = (int)&_sidcrt_bin_end - (int)_sidcrt_bin_start;
    uint8_t *sid_rom_area = new uint8_t[CART_SIZE];
    sid_cart.name = "SID Player Cartridge";
    sid_cart.custom_addr = sid_rom_area;
    sid_cart.length = CART_SIZE;
    sid_cart.type = CART_TYPE_8K;
    sid_cart.require = CART_UCI_DFFC;

    memcpy(sid_rom_area, _sidcrt_bin_start, size);
    printf("%d bytes copied into sid_cart.\n", size);

    int mus_crt_size = (int)&_muscrt_bin_end - (int)_muscrt_bin_start;
    uint8_t *mus_rom_area = new uint8_t[CART_SIZE];
    mus_cart.name = "MUS Player Cartridge";
    mus_cart.custom_addr = mus_rom_area;
    mus_cart.length = CART_SIZE;
    mus_cart.type = CART_TYPE_8K;
    mus_cart.require = CART_UCI_DFFC;

    memcpy(mus_rom_area, _muscrt_bin_start, mus_crt_size);
    printf("%d bytes copied into mus_cart.\n", mus_crt_size);
}
InitFunction sidCart_initializer("SID Cart", initSidCart, NULL, NULL);

// on U64, this function will fall through in the audio configurator. On other platforms, the function below (empty)
// will be called.
bool SidAutoConfig(int count, t_sid_definition *requests, bool forceUltiSids, bool fmOpl) __attribute__((weak));

bool SidAutoConfig(int count, t_sid_definition *requests, bool forceUltiSids, bool fmOpl) { return true; }

// without a mixer, the player mutes the chips itself during a pause
uint8_t SidPauseMode(bool fmOpl) __attribute__((weak));

uint8_t SidPauseMode(bool fmOpl) { return 0; }

// without a mixer, the drives and the tape are heard as they are
void SidTuneState(int state) __attribute__((weak));

void SidTuneState(int state) { }

int SidAutoConfigCheck(int count, t_sid_definition *requests, int *withUltiSids) __attribute__((weak));

int SidAutoConfigCheck(int count, t_sid_definition *requests, int *withUltiSids)
{
    *withUltiSids = count;
    return count;
}

// without knowledge of the SID chips, the player detects the SID model of each SID
void SidChipNames(int count, const t_sid_definition *requested, char (*names)[SID_CHIP_NAME_LENGTH + 1]) __attribute__((weak));

void SidChipNames(int count, const t_sid_definition *requested, char (*names)[SID_CHIP_NAME_LENGTH + 1])
{
    for (int i = 0; i < count; i++) {
        names[i][0] = 0;
    }
}

/*
 * Information for the player about the SID chips that play the tune, at $B200 of the
 * player cartridge (after the song lengths at $B000):
 *   $B200      version, SID_INFO_VERSION (otherwise the player has no information)
 *   $B201      number of SIDs of the tune
 *   $B202      how the firmware mutes the tune in the mixer while the player pauses it
 *              (SidPauseMode, CTRL_CMD_PAUSE_TUNE), 0: the player mutes the chips itself
 *   $B210-$B21F address of each SID, e.g. $42 for $D420
 *   $B220-$B22F index of the chip that plays each SID
 *   $B230-     a 16 byte record per chip: the name in upper case ASCII, terminated by $00.
 *              An empty name means that the player detects the SID model.
 */
#define SID_INFO_OFFSET    0x3200
#define SID_INFO_VERSION   1
#define SID_INFO_PAUSE     0x02
#define SID_INFO_ADDRESSES 0x10
#define SID_INFO_CHIPS     0x20
#define SID_INFO_RECORDS   0x30
#define SID_INFO_RECORD_SIZE 16
#define SID_INFO_MAX_RECORDS ((256 - SID_INFO_RECORDS) / SID_INFO_RECORD_SIZE)

static void writeSidChipInfo(uint8_t *info, int count, const t_sid_definition *requests, uint8_t pauseMode)
{
    char names[MAX_SID_CHIPS][SID_CHIP_NAME_LENGTH + 1];
    memset(names, 0, sizeof(names));
    SidChipNames(count, requests, names);

    memset(info, 0, 256);
    info[1] = (uint8_t)count;
    info[SID_INFO_PAUSE] = pauseMode;
    int records = 0;
    for (int i = 0; i < count; i++) {
        names[i][SID_CHIP_NAME_LENGTH] = 0;
        int r;
        for (r = 0; r < records; r++) {
            if (!strcmp((char *)&info[SID_INFO_RECORDS + r * SID_INFO_RECORD_SIZE], names[i])) {
                break;
            }
        }
        if (r == records) {
            if (records == SID_INFO_MAX_RECORDS) {
                r = records - 1; // can't happen, there are fewer chips
            } else {
                strcpy((char *)&info[SID_INFO_RECORDS + r * SID_INFO_RECORD_SIZE], names[i]);
                records++;
            }
        }
        info[SID_INFO_ADDRESSES + i] = requests[i].baseAddress;
        info[SID_INFO_CHIPS + i] = (uint8_t)r;
        printf("SID %d at $D%02X0 plays on '%s'\n", i + 1, requests[i].baseAddress, names[i][0] ? names[i] : "(detect)");
    }
    info[0] = SID_INFO_VERSION;
}

// an unknown SID model accepts any SID, additional SID chips default to the model of SID #1
static void setRequestedSidTypes(t_sid_definition *requests, int count)
{
    if (!requests[0].sidType) {
        requests[0].sidType = 3;
    }
    for (int i = 1; i < count; i++) {
        if (!requests[i].sidType) {
            requests[i].sidType = requests[0].sidType;
        }
    }
}

/*
 * Configures the SID chips the tune needs and prepares the SID header for the
 * player cartridge, which only knows the v3/v4 layout: the addresses of SID #2
 * and #3 at +7A/+7B and their SID models in flags bits 6-9.
 */
bool FileTypeSID ::ConfigSIDs(void)
{
    t_sid_definition requests[MAX_SID_CHIPS];
    int count = getSidConfig(sid_header, header_version, requests);
    if (count < 1) { // can't happen, the configuration is validated in processHeader
        count = 1;
        requests[0].baseAddress = 0x40;
        requests[0].sidType = 0;
        requests[0].panning = SID_PAN_NONE;
    }

    // read before the flags are rewritten for the player below
    uint16_t flags = (uint16_t(sid_header[0x76]) << 8) | sid_header[0x77];
    bool fmOpl = (header_version == 5) && (flags & FLAGS_FM_OPL);

    // header for the player: invalid v3/v4 addresses, the v2 song length hack and the
    // v5 multi-SID configuration and panning bits are replaced by the v3/v4 layout
    sid_header[0x7A] = (count > 1) ? requests[1].baseAddress : 0;
    sid_header[0x7B] = (count > 2) ? requests[2].baseAddress : 0;
    if (header_version >= 3) {
        sid_header[0x77] = (sid_header[0x77] & 0x3F) | ((count > 1) ? (requests[1].sidType << 6) : 0);
        sid_header[0x76] = (sid_header[0x76] & 0xFC) | ((count > 2) ? requests[2].sidType : 0);
    }

    setRequestedSidTypes(requests, count);
    bool configured = SidAutoConfig(count, requests, force_ulti_sids, fmOpl);

    // the cartridge is already running, it reads the information after the handshake
    writeSidChipInfo(C64 ::get_cartridge_rom_addr() + SID_INFO_OFFSET, count, requests, SidPauseMode(fmOpl));
    return configured;
}

/*
 * Checks if the SID chips the tune needs can be configured. When the UltiSIDs
 * are not allowed but would play more of them, the user is asked to use the
 * UltiSIDs for this tune only. Otherwise the user is warned when not all of
 * them can be configured. Without a user interface the setting is kept.
 */
void FileTypeSID ::checkSidConfig(void)
{
    force_ulti_sids = false;

    t_sid_definition requests[MAX_SID_CHIPS];
    int count = getSidConfig(sid_header, header_version, requests);
    if (count < 1) {
        return;
    }
    setRequestedSidTypes(requests, count);

    int withUltiSids = count;
    int available = SidAutoConfigCheck(count, requests, &withUltiSids);
    if (available >= count) {
        return;
    }

    bool ask = (withUltiSids > available);
    char message[128];
    int len = sprintf(message, "This tune needs %d SID chip%s.\n", count, (count == 1) ? "" : "s");
    if (ask) {
        len += sprintf(message + len, "The sockets can play %d.\n", available);
        if (withUltiSids < count) {
            len += sprintf(message + len, "With UltiSID, %d can be played.\n", withUltiSids);
        }
        sprintf(message + len, "Use UltiSID for this tune?");
    } else {
        sprintf(message + len, "Only %d can be configured.", available);
    }
    printf("Warning: %s\n", message);

    if (!cmd || !cmd->user_interface) {
        return; // nobody to ask, keep the setting
    }
    if (ask) {
        force_ulti_sids = (cmd->user_interface->popup(message, BUTTON_YES | BUTTON_NO) == BUTTON_YES);
    } else {
        cmd->user_interface->popup(message, BUTTON_OK);
    }
}

/*************************************************************/
/* SID File Browser Handling                                 */
/*************************************************************/

// Replaces the extension of a file name, which can have a path in front and so be of any length.
static void with_extension(const char *filename, const char *ext, mstring &result)
{
    int size = strlen(filename) + strlen(ext) + 2;
    char *buffer = new char[size];
    strcpy(buffer, filename);
    set_extension(buffer, ext, size);
    result = buffer;
    delete[] buffer;
}

FileTypeSID ::FileTypeSID(BrowsableDirEntry *node)
{
    printf("Creating SID type from info: %s\n", node->getName());
    fm = FileManager ::getFileManager();
    file = NULL;
    header_valid = false;
    number_of_songs = 0;
    cmd = NULL;
    load_length = 0;
    song_length_entries = 0;
    has_embedded_song_lengths = false;
    memset(metadata, 0, sizeof(metadata));
    force_ulti_sids = false;

    path_string = node->getPath()->get_path();
    file_string = node->getName();

    mstring ssl("SONGLENGTHS/");
    ssl += node->getName();
    with_extension(ssl.c_str(), ".ssl", ssl_filename);

    FileInfo *inf = node->getInfo();
    mus_file = strcmp(inf->extension, "MUS") == 0 || strcmp(inf->extension, "STR") == 0;
    sid_file = !mus_file;
}

FileTypeSID ::FileTypeSID(const char *filename, const char *sslfile, bool mus)
{
    printf("Creating a SID file '%s' with SSL: '%s'\n", filename, sslfile);
    fm = FileManager ::getFileManager();
    file = NULL;
    header_valid = false;
    number_of_songs = 0;
    cmd = NULL;
    load_length = 0;
    song_length_entries = 0;
    has_embedded_song_lengths = false;
    memset(metadata, 0, sizeof(metadata));
    force_ulti_sids = false;

    file_string = filename;
    ssl_filename = sslfile;

    mus_file = mus;
    sid_file = !mus;
}

FileTypeSID ::~FileTypeSID()
{
    if (file)
        fm->fclose(file);
}

int FileTypeSID ::readHeader(void)
{
    int b, i, entries;
    uint32_t bytes_read;
    uint32_t *magic;
    FRESULT fres;

    // if we didn't open the file yet, open it now
    if (!file) {
        fres = fm->fopen(path_string.c_str(), file_string.c_str(), FA_READ, &file);

        if (fres != FR_OK) {
            printf("opening file was not successful. %s\n", FileSystem ::get_error_string(fres));
            return SSRET_CANNOT_OPEN_FILE;
        }
    } else {
        if (file->seek(0) != FR_OK) {
            fm->fclose(file);
            file = NULL;
            return SSRET_FILE_SEEK_FAILED;
        }
    }

    fres = file->read(sid_header, 0x7e, &bytes_read);
    if (fres != FR_OK) {
        fm->fclose(file);
        file = NULL;
        return SSRET_FILE_READ_FAILED;
    }

    // header checks
    magic = (uint32_t *)sid_header;
    if ((cpu_to_32le(*magic) != magic_rsid) && (cpu_to_32le(*magic) != magic_psid)) {
        printf("Filetype not as expected. (%08x)\n", *magic);
        fm->fclose(file);
        file = NULL;
        return SSRET_ERROR_IN_FILE_FORMAT;
    }

    fm->fclose(file);
    file = NULL;
    header_valid = true;
    return 0;
}

SubsysResultCode_e FileTypeSID ::processHeader(void)
{
    header_version = ((int)sid_header[0x04]) << 8;
    header_version |= (int)sid_header[0x05];
    file_version = header_version;

    data_offset = uint32_t(sid_header[0x06]) << 8;
    data_offset |= sid_header[0x07];

    if ((header_version < 1) || (header_version > MAX_HEADER_VERSION)) {
        printf("Unsupported SID file version: %d\n", header_version);
        return SSRET_ERROR_IN_FILE_FORMAT;
    }
    if (data_offset < SID_HEADER_SIZE_V1) {
        printf("Invalid data offset in SID header: %04x\n", data_offset);
        return SSRET_ERROR_IN_FILE_FORMAT;
    }

    if ((header_version == 1) || (data_offset < 0x7C)) {
        // convert header to V2 header: v1 has no fields after the strings, so +76-+7B are C64
        // data or garbage, also when the data offset is not $76
        for (int i = SID_HEADER_SIZE_V1; i < 0x7C; i++) {
            sid_header[i] = 0;
        }
        sid_header[0x04] = 0;
        sid_header[0x05] = 2;
        header_version = 2;
    }

    // clear the flags that this version does not define, so that neither the firmware nor the
    // player interprets them: bits 6-7 are the model of SID #2 (v3-v4), bits 8-9 the model of
    // SID #3 (v4), bits 10-11 are defined in v5 only and bits 12-15 are reserved
    static const uint16_t defined_flags[MAX_HEADER_VERSION + 1] = {0, 0, 0x003F, 0x00FF, 0x03FF, 0x0FFF};
    sid_header[0x76] &= uint8_t(defined_flags[header_version] >> 8);
    sid_header[0x77] &= uint8_t(defined_flags[header_version]);

    // pageLength must be 0 when startPage is 0 (the memory outside the load range is free) or
    // $FF (no free page). The player reads it in both cases: with startPage $FF and a pageLength
    // from 2 it would place itself at $FF00.
    if ((sid_header[0x78] == 0x00) || (sid_header[0x78] == 0xFF)) {
        sid_header[0x79] = 0;
    }

    // must happen before createMusHeader, which keeps the title
    readMetadata(sid_header, header_version, metadata);

    t_sid_definition sids[MAX_SID_CHIPS];
    if (getSidConfig(sid_header, header_version, sids) < 0) {
        printf("Invalid multi-SID configuration: %02x %02x\n", sid_header[0x7A], sid_header[0x7B]);
        return SSRET_ERROR_IN_FILE_FORMAT;
    }

    number_of_songs = ((int)sid_header[0x0e]) << 8;
    number_of_songs |= (int)sid_header[0x0f];

    bool valid_number_of_songs = (number_of_songs >= 1) && (number_of_songs <= MAX_SONGS);
    if (!valid_number_of_songs) {
        printf("Invalid number of songs: %d, using 1\n", number_of_songs);
        number_of_songs = 1;
        sid_header[0x0e] = 0;
        sid_header[0x0f] = 1;
    }

    // a start song of 0 or beyond the number of songs selects the first song
    int start_song = ((int)sid_header[0x10]) << 8;
    start_song |= (int)sid_header[0x11];
    if ((start_song < 1) || (start_song > number_of_songs)) {
        sid_header[0x10] = 0;
        sid_header[0x11] = 1;
    }

    // must be determined before createMusHeader, which clears the flags
    song_length_entries = 0;
    if ((header_version >= 5) && (sid_header[0x76] & FLAGS_HI_EMBEDDED_SONG_LENGTHS)) {
        if (valid_number_of_songs) {
            song_length_entries = number_of_songs;
        } else {
            // the size of the song length table is unknown when the number of songs is invalid
            printf("Embedded song lengths ignored.\n");
        }
    }

    if ((sid_header[0x77] & 1) == 1) {
        createMusHeader();
    }
    return SSRET_OK;
}

int FileTypeSID ::createMusHeader(void)
{
    mus_file = true;
    header_version = 3; // version 3 for support of 2nd SID chip
    number_of_songs = 1;
    song = 1;

    // the MUS player shows only the title: of the SID file, or else the file name
    if (!sid_file) {
        metadata[0][0] = 0;
    }
    metadata[1][0] = 0;
    metadata[2][0] = 0;
    memset(sid_header, 0, sizeof(sid_header));

    sid_header[0x00] = 'P';
    sid_header[0x01] = 'S';
    sid_header[0x02] = 'I';
    sid_header[0x03] = 'D';

    sid_header[0x05] = (uint8_t)header_version;
    sid_header[0x07] = 0x7C; // header size

    sid_header[0x0A] = 0xEC; // init address
    sid_header[0x0B] = 0x60;
    sid_header[0x0C] = 0xEC; // play address
    sid_header[0x0D] = 0x80;

    sid_header[0x0F] = (uint8_t)number_of_songs;
    sid_header[0x11] = 0x01; // default song 1

    sid_header[0x15] = 0x01; // play at CIA speed

    sid_header[0x77] = 0x29; // default flags set for 8580, NTSC and MUS data only

    if (metadata[0][0] == 0) {
        // set filename as title, without the path runners:sidplay passes in
        const char *filename = file_string.c_str();
        const char *slash = strrchr(filename, '/');
        if (slash) {
            filename = slash + 1;
        }
        int size = strlen(filename);

        // truncate filename where extension begins
        for (int i = size - 1; i > 0; i--) {
            if (filename[i] == '.') {
                size = i;
                break;
            }
        }
        if (size > METADATA_SIZE) {
            size = METADATA_SIZE;
        }

        for (int b = 0; b < size; b++) {
            char c = filename[b];
            if (c == 0x5f) {
                c = 0x20; // convert underscore to space
            }
            metadata[0][b] = c;
        }
        metadata[0][size] = 0;
    }

    header_valid = true;
    return number_of_songs;
}

// the clock of the header flags, bits 2-3
static const char *clockName(int clock)
{
    static const char *names[4] = {"unknown", "PAL", "NTSC", "PAL and NTSC"};
    return names[clock & 3];
}

// a SID model of the header flags
static const char *sidModelName(int model)
{
    static const char *names[4] = {"unknown", "6581", "8580", "6581 and 8580"};
    return names[model & 3];
}

void FileTypeSID ::showInfo()
{
    StreamTextLog stream(1024);

    char new_name[METADATA_SIZE + 1];
    for (int b = 0; b < 3; b++) {
        // the complete field, not limited to the 32 characters of the player screen
        int len = strlen(metadata[b]);
        memcpy(new_name, metadata[b], len + 1);

        // convert special characters not in petscii to their equivalent
        for (int j = 0; j < len; j++) {
            uint8_t c = new_name[j];
            for (int i = 0; i < sizeof(ascii); i++) {
                if (c == ascii[i]) {
                    new_name[j] = petscii[i];
                    break;
                }
            }
        }

        stream.format("%s\n", new_name);
        if (mus_file) {
            break; // only show the title of the MUS file
        }
    }

    // the player shows none of this: the clock and SID model it shows are the ones it detects
    uint16_t flags = (uint16_t(sid_header[0x76]) << 8) | sid_header[0x77];
    bool rsid = (sid_header[0] == 'R');
    if (!mus_file) {
        stream.format("\nFormat: %s V%d\n", rsid ? "RSID" : "PSID", file_version);
        stream.format("Clock: %s\n", clockName((flags >> 2) & 3));
        if (!rsid && (flags & 2)) {
            stream.format("PlaySID specific\n");
        }

        // the player screen shows at most 3 SID chips, so list all of them here
        t_sid_definition sids[MAX_SID_CHIPS];
        int sid_count = getSidConfig(sid_header, header_version, sids);
        bool same_model = true;
        for (int i = 1; i < sid_count; i++) {
            same_model &= (sids[i].sidType == sids[0].sidType);
        }
        if (same_model) {
            stream.format("SID model: %s\n", sidModelName(sids[0].sidType));
        }
        if (sid_count > 1) {
            stream.format("SID chips: %d\n", sid_count);
            for (int i = 0; i < sid_count; i++) {
                if (same_model) {
                    // six addresses per line
                    bool last = (i % 6 == 5) || (i == sid_count - 1);
                    stream.format("$D%02X0%s", sids[i].baseAddress, last ? "\n" : " ");
                } else {
                    stream.format("$D%02X0 %s\n", sids[i].baseAddress, sidModelName(sids[i].sidType));
                }
            }
        }
        if (flags & FLAGS_FM_OPL) {
            stream.format("FM OPL chip: yes\n");
        }
    }

    uint16_t loadAddress = 0;
    int length;
    bool loaded = (readLoadRange(&loadAddress, &length) == SSRET_OK);
    stream.format("\n");
    if (loaded && length) {
        stream.format("Load: $%04X-$%04X (%d bytes)\n", loadAddress, loadAddress + length - 1, length);
    } else if (loaded) {
        stream.format("Load: $%04X (no data)\n", loadAddress);
    }

    if (!mus_file) {
        uint16_t init = (uint16_t(sid_header[0x0A]) << 8) | sid_header[0x0B];
        uint16_t play = (uint16_t(sid_header[0x0C]) << 8) | sid_header[0x0D];
        if (rsid && (flags & 2)) {
            stream.format("Init: BASIC\n"); // the tune is started with RUN
        } else if (init || loaded) {
            stream.format("Init: $%04X\n", init ? init : loadAddress); // 0 is the load address
        }
        if (play) {
            stream.format("Play: $%04X\n", play);
        } else {
            stream.format("Play: set up by init\n"); // the tune installs its own interrupt
        }

        // startPage +78 and pageLength +79, not in a v1 header
        int page = sid_header[0x78];
        int pages = sid_header[0x79];
        if (file_version >= 2) {
            if (page == 0x00) {
                stream.format("Free pages: outside load range\n");
            } else if ((page == 0xFF) || (pages == 0)) {
                stream.format("Free pages: none\n");
            } else {
                stream.format("Free pages: $%02X00-$%04X\n", page, (page + pages) * 256 - 1);
            }
        }
    }

    stream.format("\nNumber of songs: %d\n", number_of_songs);
    uint16_t sng = ((uint16_t)sid_header[0x10]) << 8;
    sng |= sid_header[0x11];
    stream.format("Default song: %d\n", sng);

    if (!mus_file && !rsid) {
        // a bit per song from bit 0 for song 1, the songs from 32 on use bit 31; RSID tunes
        // set up their own timing
        uint32_t speed = (uint32_t(sid_header[0x12]) << 24) | (uint32_t(sid_header[0x13]) << 16) |
                         (uint32_t(sid_header[0x14]) << 8) | sid_header[0x15];
        uint32_t songs = (number_of_songs >= 32) ? 0xFFFFFFFF : ((1UL << number_of_songs) - 1);
        speed &= songs;
        stream.format("Speed: %s\n", (speed == 0) ? "VBI" : (speed == songs) ? "CIA" : "VBI and CIA");
    }
    if (song_length_entries) {
        stream.format("Song lengths: embedded\n");
    }

    cmd->user_interface->run_editor(stream.getText(), stream.getLength());
    // stream gets out of scope.
}

int FileTypeSID ::fetch_context_items(IndexedList<Action *> &list)
{
    if (!header_valid) {
        if (mus_file && !sid_file) {
            createMusHeader();
        } else if ((readHeader() != 0) || (processHeader() != SSRET_OK)) {
            // don't process or offer to play a header that could not be read or is invalid
            header_valid = false;
        }

        if (!header_valid) {
            return 0;
        }
    }

    if (!(C64::getMachine()->exists())) {
        return 0;
    }
    list.append(new Action("Play Main Tune", FileTypeSID ::execute_st, SIDFILE_PLAY_MAIN, (int)this));
    list.append(new Action("Show Info", FileTypeSID ::execute_st, SIDFILE_SHOW_INFO, (int)this));

    if (number_of_songs > 1) {
        char buffer[16];
        for (int i = 0; i < number_of_songs; i++) {
            sprintf(buffer, "Play Song %d", i + 1);
            list.append(new Action(buffer, FileTypeSID ::execute_st, i + 1, (int)this));
        }
        return number_of_songs + 2;
    }
    return 2;
}

FileType *FileTypeSID ::test_type(BrowsableDirEntry *obj)
{
    FileInfo *inf = obj->getInfo();
    if ((strcmp(inf->extension, "SID") == 0) || (strcmp(inf->extension, "MUS") == 0) ||
        (strcmp(inf->extension, "STR") == 0))
        return new FileTypeSID(obj);
    return NULL;
}

SubsysResultCode_e FileTypeSID ::execute_st(SubsysCommand *cmd)
{
    printf("FileTypeSID :: execute_st: Mode = %p\n", cmd->mode);
    return ((FileTypeSID *)cmd->mode)->execute(cmd);
}

/*
const char *FileTypeSID ::get_error(int err)
{
    const char *errors[] = {"",
                            "Can't open file",
                            "File seek failed",
                            "Can't read header",
                            "File type error",
                            "Internal error",
                            "No memory location for player data",
                            "Illegal: Load rolls over $FFFF",
                            "Song Number out of Range",
                            "Unknown Command"};

    return errors[err];
}
*/

SubsysResultCode_e FileTypeSID ::execute(SubsysCommand *cmd)
{
    SubsysResultCode_e error = SSRET_OK;

    int selection = cmd->functionID;
    this->cmd = cmd;

    if (selection == SIDFILE_PLAY_MAIN) {
        error = prepare(true);
    } else if (selection == SIDFILE_SHOW_INFO) {
        showInfo();
    } else if (selection <= 0x100) {
        song = uint16_t(selection);
        error = prepare(false);
    } else {
        this->cmd = 0;
        return SSRET_UNDEFINED_COMMAND;
    }
    if (error != SSRET_OK) {
        if (cmd->user_interface) {
            cmd->user_interface->popup(SubsysCommand::error_string(error), BUTTON_OK);
        } else {
            printf("Error: %s\n", SubsysCommand::error_string(error));
        }
        if (file) {
            fm->fclose(file);
            file = NULL;
        }
    }
    this->cmd = 0;
    return error;
}

void FileTypeSID ::readSongLengths(void)
{
    File *sslFile;
    uint8_t *sid_rom;

    if (mus_file) {
        sid_rom = (uint8_t *)mus_cart.custom_addr;
    } else {
        sid_rom = (uint8_t *)sid_cart.custom_addr;
    }
    // just clear the first few bytes for the player to know there
    // are no song lengths loaded
    memset(sid_rom + SONG_LENGTHS_OFFSET, 0, 512);

    uint32_t songLengthsArrayLength = 0;
    if (has_embedded_song_lengths) {
        // song lengths embedded in the SID file take precedence over an external SSL file
        memcpy(sid_rom + SONG_LENGTHS_OFFSET, embedded_song_lengths, number_of_songs * 2);
        printf("Embedded song lengths used for %d songs.\n", number_of_songs);
    } else if (fm->fopen(path_string.c_str(), ssl_filename.c_str(), FA_READ, &sslFile) == FR_OK) {
        sslFile->read(sid_rom + SONG_LENGTHS_OFFSET, 512, &songLengthsArrayLength);
        printf("Song length array loaded. %d bytes\n", songLengthsArrayLength);
        fm->fclose(sslFile);
    } else {
        printf("Cannot open file with song lengths.\n");

        if (sid_header[0x04] == 2) { // check if version of header is 2 (little endian)
            // support song length for hacked SID files
            // only song length of first song is support
            // no song length for 2SID and 3SID songs is supported
            if ((sid_header[0x7B] < 0xA0) && ((sid_header[0x7B] & 0x0F) < 0x0A) && (sid_header[0x7A] < 0xA0) &&
                ((sid_header[0x7A] & 0x0F) < 0x0A)) {

                int song_index = (default_song - 1) * 2;
                sid_rom[SONG_LENGTHS_OFFSET + song_index] = sid_header[0x7B];
                sid_rom[SONG_LENGTHS_OFFSET + 1 + song_index] = sid_header[0x7A];
            }

            // clean-up SID header
            sid_header[0x7A] = 0;
            sid_header[0x7B] = 0;
        }
    }

    // if not all song lengths are set or if value is invalid, set the default value
    for (int i = 0; i < number_of_songs * 2; i = i + 2) {
        uint8_t minutes = sid_rom[SONG_LENGTHS_OFFSET + i];
        uint8_t seconds = sid_rom[SONG_LENGTHS_OFFSET + 1 + i];

        // check if values are real BCD values
        if ((minutes > 0x99) || ((minutes & 0x0F) > 0x09) || (seconds > 0x59) || ((seconds & 0x0F) > 0x09)) {
            sid_rom[SONG_LENGTHS_OFFSET + i] = 0;
            sid_rom[SONG_LENGTHS_OFFSET + 1 + i] = 0;
            minutes = 0;
            seconds = 0;
        }

        if ((minutes == 0) && (seconds == 0)) {
            sid_rom[SONG_LENGTHS_OFFSET + i] = mus_file ? DEFAULT_SONG_LENGTH_MUS : DEFAULT_SONG_LENGTH_SID;
        }
    }
}

// reads the v5 song length table at the end of the SID file and converts it to the SSL format
SubsysResultCode_e FileTypeSID ::readEmbeddedSongLengths(uint32_t table_offset)
{
    uint8_t buffer[64 * V5_SONG_LENGTH_ENTRY_SIZE];
    uint32_t bytes_read;

    if (file->seek(table_offset) != FR_OK) {
        return SSRET_FILE_SEEK_FAILED;
    }

    memset(embedded_song_lengths, 0, sizeof(embedded_song_lengths));
    for (int song_index = 0; song_index < song_length_entries;) {
        int count = song_length_entries - song_index;
        if (count > 64) {
            count = 64;
        }
        uint32_t size = count * V5_SONG_LENGTH_ENTRY_SIZE;
        if ((file->read(buffer, size, &bytes_read) != FR_OK) || (bytes_read != size)) {
            return SSRET_FILE_READ_FAILED;
        }
        for (int i = 0; i < count; i++, song_index++) {
            convertV5SongLength(&buffer[i * V5_SONG_LENGTH_ENTRY_SIZE], &embedded_song_lengths[song_index * 2]);
        }
    }
    has_embedded_song_lengths = true;
    return SSRET_OK;
}

bool FileTypeSID ::tryLoadStereoMus(int offset)
{
    if (mus_file) {
        File *strFile;

        mstring filename;
        with_extension(file_string.c_str(), ".str", filename);

        if (fm->fopen(path_string.c_str(), filename.c_str(), FA_READ, &strFile) == FR_OK) {
            if (strFile->seek(2) != FR_OK) { // skip first 2 bytes
                fm->fclose(strFile);
                return false;
            }

            int offsetEnd = loadFile(strFile, offset, 65536);
            if (offsetEnd > offset) {
                end = offsetEnd;
                return true;
            }
        }
    }
    return false;
}

// The file with the C64 data: for a selected .str file, the .mus file that goes with it.
void FileTypeSID ::getDataFileName(mstring &filename)
{
    if (mus_file && !sid_file) {
        with_extension(file_string.c_str(), ".mus", filename);
    } else {
        filename = file_string;
    }
}

/*
 * Positions the file at the first byte of the C64 data, after the processed header.
 * input:  dataOffset - where the data starts in the file: the data offset of the processed
 *                      header, 0 for a MUS file
 * output: loadAddress - $1000 for MUS data, which follows its own load address, otherwise
 *                       the load address of the header, or when that is 0 the one in front of
 *                       the data, stored little-endian and not loaded
 *         bytesToSkip - the number of bytes in front of the C64 data
 */
SubsysResultCode_e FileTypeSID ::seekC64Data(File *f, uint32_t dataOffset, uint16_t *loadAddress, int *bytesToSkip)
{
    uint16_t address;
    *bytesToSkip = 0;
    if (sid_header[0x77] & 1) {
        address = 0x1000; // sidplayer music data at $1000
        *bytesToSkip = 2;
    } else {
        address = uint16_t(sid_header[0x08]) << 8;
        address |= sid_header[0x09];
    }

    if (f->seek(dataOffset + *bytesToSkip) != FR_OK) {
        return SSRET_FILE_SEEK_FAILED;
    }

    if (address == 0) {
        uint32_t bytes_read;
        if (f->read(&address, 2, &bytes_read) != FR_OK) {
            return SSRET_FILE_READ_FAILED;
        }
        address = le2cpu(address);
        *bytesToSkip = 2;
    }
    *loadAddress = address;
    return SSRET_OK;
}

/*
 * Reads where the C64 data loads, as prepare loads it, for the processed header: without the
 * load address in front of the data and the v5 song length table at the end of the file. Leaves
 * the members that prepare sets (start, data_offset) as they are.
 * output: loadAddress - the load address
 *         length - the number of bytes to load
 */
SubsysResultCode_e FileTypeSID ::readLoadRange(uint16_t *loadAddress, int *length)
{
    mstring filename;
    getDataFileName(filename);

    File *f;
    if (fm->fopen(path_string.c_str(), filename.c_str(), FA_READ, &f) != FR_OK) {
        return SSRET_CANNOT_OPEN_FILE;
    }
    uint32_t dataOffset = (mus_file && !sid_file) ? 0 : data_offset;
    int size = int(f->get_size()) - song_length_entries * V5_SONG_LENGTH_ENTRY_SIZE;
    int bytesToSkip;
    SubsysResultCode_e result = seekC64Data(f, dataOffset, loadAddress, &bytesToSkip);
    fm->fclose(f);

    *length = size - int(dataOffset) - bytesToSkip;
    if (*length < 0) {
        *length = 0;
    }
    return result;
}

SubsysResultCode_e FileTypeSID ::prepare(bool use_default)
{
    if (use_default) {
        printf("PREPARE DEFAULT SONG in %s.\n", file_string.c_str());
    } else {
        printf("PREPARE SONG #%d in %s.\n", song, file_string.c_str());
    }

    FileInfo *info;
    uint32_t bytes_read;
    int error = 0;
    int length;

    mstring filename;
    getDataFileName(filename);

    // reload header, reset state of file
    uint32_t *magic = (uint32_t *)sid_header;
    if (!file) {
        printf("Open: '%s' / '%s'\n", path_string.c_str(), filename.c_str());
        if (fm->fopen(path_string.c_str(), filename.c_str(), FA_READ, &file) != FR_OK) {
            file = NULL;
            return SSRET_CANNOT_OPEN_FILE;
        }
    }
    if (file->seek(0) != FR_OK) {
        return SSRET_FILE_SEEK_FAILED;
    }

    int bytesToSkip = 0;
    uint32_t file_size = file->get_size();
    has_embedded_song_lengths = false;

    if (mus_file && !sid_file) {
        createMusHeader();
        data_offset = 0;
    } else {
        if (file->read(sid_header, 0x7E, &bytes_read) != FR_OK) {
            return SSRET_FILE_READ_FAILED;
        }
        if ((cpu_to_32le(*magic) != magic_rsid) && (cpu_to_32le(*magic) != magic_psid)) {
            printf("Filetype not as expected. (%08x)\n", *magic);
            return SSRET_ERROR_IN_FILE_FORMAT;
        }

        SubsysResultCode_e result = processHeader();
        if (result != SSRET_OK) {
            return result;
        }

        if (song_length_entries) {
            // v5: the song length table occupies the final bytes of the file and is not part of the C64 data
            uint32_t table_size = song_length_entries * V5_SONG_LENGTH_ENTRY_SIZE;
            if (file_size < data_offset + 2 + table_size) {
                printf("Invalid song length table.\n");
                return SSRET_ERROR_IN_FILE_FORMAT;
            }
            file_size -= table_size;

            result = readEmbeddedSongLengths(file_size);
            if (result != SSRET_OK) {
                return result;
            }
        }
    }

    SubsysResultCode_e seek_result = seekC64Data(file, data_offset, &start, &bytesToSkip);
    if (seek_result != SSRET_OK) {
        return seek_result;
    }

    // the player reads the load address at +08, also for the load address that was in front
    // of the C64 data, and places its code and screen using it. Big endian like the file: the
    // header is converted to little endian below. The data offset is $7C for the player, whose
    // header ends with the offsets of author and released and the load end address.
    sid_header[0x06] = 0;
    sid_header[0x07] = 0x7C;
    sid_header[0x08] = uint8_t(start >> 8);
    sid_header[0x09] = uint8_t(start & 0xFF);
    writePlayerMetadata(sid_header, metadata);

    length = int(file_size) - int(data_offset) - bytesToSkip;
    if (length <= 0) {
        printf("No C64 data after the header.\n");
        return SSRET_ERROR_IN_FILE_FORMAT;
    }
    load_length = length;
    end = start + length;

    sid_header[0x7e] = uint8_t(end & 0xFF);
    sid_header[0x7f] = uint8_t(end >> 8);

    // Wider than 'end', which holds $10000 as $0000 for a tune whose last byte is $FFFF.
    int load_end = start + length;
    if (load_end < start || load_end > 0x10000) {
        printf("Wrap around $0000!\n");
        return SSRET_SID_ROLLOVER;
    }

    // Refuse a tune that leaves no room for the SID player, which would otherwise copy itself
    // over the zero page and the stack. MUS files are not checked: the MUS player uses fixed
    // memory locations.
    if (!mus_file && !checkPlayerPages(sid_header, start, load_end)) {
        printf("No room for the SID player: no two free pages at $0400-$9FFF or $C000-$CFFF.\n");
        return SSRET_SID_NO_ROOM_FOR_PLAYER;
    }

    if (start >= 0x03c0) {
        header_location = 0x0340;
    } else if (load_end < 0xff70) {
        header_location = 0xff70;
    } else {
        printf("Space for header too small.\n");
        return SSRET_SID_NO_ROOM_FOR_PLAYER;
    }

    printf("SID header address: %04x.\n", header_location);

    default_song = ((uint16_t)sid_header[0x10]) << 8;
    default_song |= sid_header[0x11];
    if (!default_song) {
        default_song = 1;
    }

    // extract default song
    if (use_default) {
        song = default_song;
        printf("Default song = %d\n", song + 1);
    }

    if (song > number_of_songs) {
        return SSRET_INVALID_SONGNR;
    }

    // write back the default song, for some players that only look here
    sid_header[0x10] = (song - 1) >> 8;
    sid_header[0x11] = (song - 1) & 0xFF;

    flags = ((uint16_t)sid_header[0x76]) << 8;
    flags |= sid_header[0x77];

    // convert big endian to little endian format
    uint16_t *pus = (uint16_t *)&sid_header[4];
    for (int i = 0; i < 7; i++, pus++)
        *pus = swap(*pus);
    header_valid = false;

    readSongLengths();

    // warn while the menu is still shown, before the C64 is taken over
    checkSidConfig();

    // before the reset that starts the player, which the drives and the tape react to
    SidTuneState(SID_TUNE_STARTING);

    // Now, start to access the C64..
    SubsysCommand *c64_command = new SubsysCommand(cmd->user_interface, SUBSYSID_C64, C64_STOP_COMMAND, (int)0, "", "");
    c64_command->execute();

    memset((void *)C64_MEMORY_BASE, 0, 1024);
    // make memory testing obsolete
    C64_POKE(0x0282, 0x08);
    C64_POKE(0x0284, 0xA0);
    C64_POKE(0x0288, 0x04);
    C64_POKE(0xDD0D, 0x7F);
    C64_PEEK(0xDD0D);
    C64_POKE(2, 0xAA); // indicate to the cart that we want to invoke the sid player

    C64_POKE(0x0162, 0); // clear address for handshake DMA load of SID file

    // leave the browser, and smoothly transition to sid/mus cart.
    if (mus_file) {
        c64_command = new SubsysCommand(cmd->user_interface, SUBSYSID_C64, C64_START_CART, (int)&mus_cart, "", "");
    } else {
        c64_command = new SubsysCommand(cmd->user_interface, SUBSYSID_C64, C64_START_CART, (int)&sid_cart, "", "");
    }
    c64_command->execute();

    load();
    return SSRET_OK;
}

/******************************************************
 * Invoking the SID player
 ******************************************************/
// precondition: C64 is booted with sid cart
// we are not in the browser
// file is open, and positioned at data position
void FileTypeSID ::load(void)
{
    printf("Loading SID..\n");

    // handshake with sid player cart
    C64 *machine = C64 ::getMachine();

    machine->stop(false);

    int timeout = 0;
    while (C64_PEEK(2) != 0x01) {
        machine->resume();
        timeout++;
        if (timeout == 30) {
            printf("Time out!\n");
            fm->fclose(file);
            file = NULL;
            machine->init_cartridge();
            SidTuneState(SID_TUNE_STOPPED);
            return;
        }
        wait_ms(25);
        printf("/");
        machine->stop(false);
    }
    // the reset that started the player has passed, the next one ends the tune
    SidTuneState(SID_TUNE_PLAYING);

    // clear the entire memory
    memset((void *)(C64_MEMORY_BASE + 0x0340), 0x00, 0xFCC0);

    int offsetLoadEnd = loadFile(file, start, load_length);
    file = NULL;

    if (mus_file) {
        configureMusEnv(offsetLoadEnd);
    }

    sid_header[0x7E] = uint8_t(end & 0xFF);
    sid_header[0x7F] = uint8_t(end >> 8);

    ConfigSIDs();

    // copy sid header into C64 memory
    memcpy((void *)(C64_MEMORY_BASE + header_location), sid_header, 0x80);

    C64_POKE(0x0164, header_location);
    C64_POKE(0x0165, header_location >> 8);

    C64_POKE(0x002D, end);
    C64_POKE(0x002E, end >> 8);
    C64_POKE(0x002F, end);
    C64_POKE(0x0030, end >> 8);
    C64_POKE(0x0031, end);
    C64_POKE(0x0032, end >> 8);
    C64_POKE(0x00AE, end);
    C64_POKE(0x00AF, end >> 8);

    C64_POKE(0x0162, 0xAA); // Handshake
    C64_POKE(0x00BA, 8);    // Load drive
    C64_POKE(0x0090, 0x40); // Load status
    C64_POKE(0x0035, 0);    // FRESPC
    C64_POKE(0x0036, 0xA0);

    //    SID_REGS(0) = 0x33; // start trace

    machine->resume();

    // In this special case, we do NOT restore the cartridge right away,
    // but we do this as soon as the button is pressed, not earlier.
    // c64_subsys->restoreCart();

    return;
}

// loads at most max_length bytes from the current file position into C64 memory
int FileTypeSID ::loadFile(File *file, int offset, int max_length)
{
    // load file in C64 memory
    int total_trans = 0;
    uint32_t bytes_read;

    int block = (8192 - offset) & 0x1FF;

    uint8_t dma_load_buffer[512];
    uint8_t *dest = (uint8_t *)(C64_MEMORY_BASE);

    while (max_length > 0) {
        if (block > max_length) {
            block = max_length; // don't load beyond the C64 data
        }
        file->read(dma_load_buffer, block, &bytes_read);
        total_trans += bytes_read;
        if ((bytes_read + offset) > 65535) {
            // printf("\nRead: %d\nmemcpy(%p, %p, %d);\n", bytes_read, &dest[offset], dma_load_buffer, 65536 - offset);
            memcpy(&dest[offset], dma_load_buffer, 65536 - offset);
            // printf("memcpy(%p, %p, %d);\n", dest, &dma_load_buffer[65536-offset], bytes_read - (65536 - offset));
            memcpy(dest, &dma_load_buffer[65536 - offset], bytes_read - (65536 - offset));
        } else {
            memcpy(&dest[offset], dma_load_buffer, bytes_read);
        }
        offset += bytes_read;
        offset &= 0xFFFF;
        if (bytes_read < block) {
            break;
        }
        max_length -= bytes_read;
        block = 512;
    }

    fm->fclose(file);

    printf("Bytes loaded: %d. $%4x-$%4x\n", total_trans, start, end);
    return offset;
}

void FileTypeSID ::configureMusEnv(int offsetLoadEnd)
{
    bool stereo = false;
    uint8_t *dest = (uint8_t *)(C64_MEMORY_BASE);

    int musTextOffset = start + ((dest[start + 1] + dest[start + 3] + dest[start + 5]) << 8) + dest[start] +
                        dest[start + 2] + dest[start + 4] + 6;
    int nextSongIndex = offsetLoadEnd;

    for (int i = musTextOffset; i < offsetLoadEnd; i++) {
        if (dest[i] == 0) {
            nextSongIndex = i + 3;
            break;
        }
    }

    if (nextSongIndex + 5 < offsetLoadEnd) {
        // one file MUS/SID file includes stereo song
        stereo = true;
        offsetLoadEnd = nextSongIndex;
    } else if (!stereo) {
        stereo = tryLoadStereoMus(offsetLoadEnd);
    }

    // install mus player
    int mus_player_size = (int)&_musplayer_bin_end - (int)_musplayer_bin_start;
    memcpy(&dest[0xe000], _musplayer_bin_start, mus_player_size);

    C64_POKE(0xEC6E, start);
    C64_POKE(0xEC70, start >> 8); // sidplayer data location

    if (stereo) {
        sid_header[0x0A] = 0x90;
        sid_header[0x0B] = 0xFC; // stereo init address (in little endian)
        sid_header[0x0C] = 0x96;
        sid_header[0x0D] = 0xFC; // stereo play address (in little endian)

        sid_header[0x7A] = 0x50;  // address of second SID chip is at $D500
        sid_header[0x77] |= 0x80; // set second SID to 8580

        C64_POKE(0xFC6E, offsetLoadEnd);
        C64_POKE(0xFC70, offsetLoadEnd >> 8); // sidplayer data location start of stereo file
    }

    if (end >= 0xC400) {
        sid_header[0x78] = 0x04;
        sid_header[0x79] = 0x0C;
    }
}

SubsysResultCode_e FileTypeSID ::play_file(const char *filename, const char *ssl_file, int song)
{
    char ext[4];
    get_extension(filename, ext, true); // in capitals, as the file browser has it
    bool mus = (strcmp(ext, "MUS") == 0) || (strcmp(ext, "STR") == 0);
    Path *ssl_path = NULL;
    FileTypeSID *sid;
    if (!ssl_file) {
        ssl_path = new Path(filename);
        mstring temp;
        with_extension(ssl_path->getLastElement(), ".ssl", temp);
        ssl_path->cd("..");
        ssl_path->cd("SONGLENGTHS");
        ssl_path->cd(temp.c_str());
        sid = new FileTypeSID(filename, ssl_path->get_path(), mus);
    } else {
        sid = new FileTypeSID(filename, ssl_file, mus);
    }
    if (song <= 0) {
        song = SIDFILE_PLAY_MAIN;
    }
    SubsysCommand *cmd = new SubsysCommand(NULL, -1, song, 0, "", "");
    SubsysResultCode_e retval = sid->execute(cmd);
    delete cmd;
    delete sid;
    if (ssl_path) {
        delete ssl_path;
    }
    return retval;
}
