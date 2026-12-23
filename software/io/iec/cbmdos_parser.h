#ifndef CBMDOS_PARSER_H
#define CBMDOS_PARSER_H

#include "mystring.h"
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <stdint.h>

typedef enum {
    e_not_set,
    e_read,
    e_write,
    e_append,
} fileaccess_t;

typedef enum {
    e_any,
    e_prg,
    e_seq,
    e_usr,
    e_rel,
    e_folder,
} filetype_t;

typedef struct {
    int partition;
    mstring path;
    mstring filename;
    bool has_wildcard;
    // IDE64 mode (SI-116a): the name was given with a type as IDEDOS writes it, NAME,D64 or
    // NAME=D64, and names only an entry that lists with that type. Empty is a file without one.
    bool typed;
    char type[4];
} filename_t;

typedef enum {
    e_stream_file,
    e_stream_buffer,
    e_stream_dir,
    e_stream_partitions,
} stream_type_t;

typedef enum {
    e_stamp_none,
    e_stamp_short,
    e_stamp_long,
} stamp_format_t;

typedef struct {
    stream_type_t stream;
    stamp_format_t timefmt;
    uint32_t min_datetime;
    uint32_t max_datetime;
    uint8_t filetypes; // P,S,U,R, B/D
    uint8_t partition_types; // one bit per CMD partition type; zero means all of them
    bool show_hidden; // =H, which adds the hidden entries to the listing (SI-134)
} dir_options_t;

const dir_options_t c_dir_options_init = { e_stream_file, e_stamp_none, 0, 0, 0x00, 0x00, false };

typedef struct {
    filename_t file;
    bool replace;
    filetype_t filetype;
    fileaccess_t access;
    dir_options_t dir_opt;
    uint16_t record_size;
    // The chained 256 byte buffers the three character form `##n` asks for, and zero for
    // the standard buffer of `#`, whose pointer starts at byte 1 rather than 0 (SI-090).
    uint8_t buffers;
} open_t;

// The syntax errors of CBM and CMD DOS (HD B-2, 1541 User's Guide).
#define ERR_SYNTAX        30 // the command was recognised, its arguments were not
#define ERR_UNKNOWN_CMD   31 // the first character is not a command letter
#define ERR_CMD_TOO_LONG  32 // the command filled the command buffer
#define ERR_ILLEGAL_NAME  33 // a wildcard or a character a name cannot carry
#define ERR_NO_NAME       34 // no name, or a colon with nothing after it
#define ERR_REPLACE_TYPE  64 // FILE TYPE MISMATCH: @ names nothing that can be replaced
#define ERR_UNKNOWN_DRIVECODE 98 // M-E: the drive code to run is not one this drive knows

// The attributes the attribute commands address (SI-076, SI-077). The drive maps them
// to whatever the medium holds, so the parser carries no file system constants.
#define IEC_ATTR_LOCKED   0x01
#define IEC_ATTR_HIDDEN   0x02
#define IEC_ATTR_ARCHIVE  0x04

// The command buffer holds 254 bytes, as on the CMD HD (HD 4-6) and on sd2iec's uIEC
// (CONFIG_COMMAND_BUFFER_SIZE). A command that fills it is refused, because whether
// anything followed cannot be told (SI-021, SI-022).
#define CBMDOS_COMMAND_BUFFER_SIZE 254

class IecCommandExecuter
{
public:
    // length_byte: B-R and B-W, which use the first byte of the block as a length (SI-094);
    // U1 and U2 do not.
    virtual int do_block_read(int chan, int part, int track, int sector, bool length_byte) { return 0; }
    virtual int do_block_write(int chan, int part, int track, int sector, bool length_byte) { return 0; }
    virtual int do_block_allocate(int part, int track, int sector, bool allocate) { return 0; }
    virtual int do_buffer_position(int chan, int pos) { return 0; }
    virtual int do_set_current_partition(int part) { return 0; }
    virtual int do_change_dir(filename_t& dest) { return 0; }
    virtual int do_make_dir(filename_t& dest) { return 0; }
    virtual int do_remove_dir(filename_t& dest) { return 0; }
    virtual int do_copy(filename_t& dest, filename_t sources[], int n) { return 0; }
    virtual int do_initialize() { return 0; }
    virtual int do_initialize_buffers() { return 0; }
    // UJ closes the data channels; cold, for U+shifted J, also returns every partition to
    // its root and selects the default one (SI-103).
    virtual int do_reset(bool cold) { return 0; }
    virtual int do_format(filename_t& dest, const char *id) { return 0; }
    virtual int do_rename(filename_t &src, filename_t &dest) { return 0; }
    virtual int do_scratch(filename_t filenames[], int n) { return 0; }
    virtual int do_cmd_response(uint8_t *data, int len) { return 0; }
    virtual int do_set_position(int chan, uint32_t pos, int recnr, int recoffset) { return 0; }
    virtual int do_pwd_command() { return 0; }
    virtual int do_get_partition_info(int part) { return 0; }
    virtual int do_set_device_number(int dev) { return 0; }
    virtual int do_restore_device_number() { return 0; } // S-D, back to the configured number
    virtual int do_set_write_protect(bool on) { return 0; } // W-1 and W-0 (SI-102)
    // The drive's own clock is the system clock plus this many seconds, which T-W sets
    // and a reset of the drive clears (SI-120).
    virtual int64_t get_clock_offset(void) { return 0; }
    virtual void set_clock_offset(int64_t seconds) { }
    // L and EH turn one attribute of one entry over; EL, EU and A set the attributes in
    // mask to those in attrib on every entry each name matches (SI-076, SI-077).
    virtual int do_toggle_attributes(filename_t& name, uint8_t bits) { return 0; }
    virtual int do_set_attributes(filename_t names[], int n, uint8_t attrib, uint8_t mask) { return 0; }
    // R-H sets the header of the directory the name's path points at, and R-P renames
    // the partition that carries a name (SI-064, SI-051).
    virtual int do_set_header(filename_t& dest, const char *id) { return 0; }
    virtual int do_rename_partition(const char *newname, const char *oldname) { return 0; }
    // IDE64 mode (doc/softiec_ide64_mode.md): whether the drive answers IDEDOS as a 1581,
    // and the start of IDEDOS's speeder, whose drive code the host put in the buffer on
    // channel code_channel. save tells its SAVE from its LOAD.
    virtual bool ide64_mode(void) { return false; }
    virtual int do_ide64_speeder(bool save, int code_channel) { return 0; }
    // The command leaves the error channel as the command before left it, so an error
    // IDEDOS ignored (63 on the OPEN of a SAVE) is still there when it reads the status.
    virtual void keep_status(void) { }
};

class IecParser
{
    IecCommandExecuter *exec;

    int block_command(const uint8_t *buffer, int len);
    int cp_command(const uint8_t *buffer, int len);
    int dir_command(const uint8_t *buffer, int len);
    int copy_command(const uint8_t *buffer, int len);
    int initialize_command(const uint8_t *buffer, int len);
    int name_and_id(const char *arg, filename_t& dest, const char *&id);
    int format_command(const uint8_t *buffer, int len);
    int position_command(const uint8_t *buffer, int len, int stripped_len);
    int rename_command(const uint8_t *buffer, int len);
    int scratch_command(const uint8_t *buffer, int len);
    int time_command(const uint8_t *buffer, int len);
    int user_command(const uint8_t *buffer, int len);
    int get_command(const uint8_t *buffer, int len);
    int memory_command(const uint8_t *buffer, int len);
    int lock_command(const uint8_t *buffer, int len);
    int swap_command(const uint8_t *buffer, int len);
    int rename_dashed_command(const uint8_t *buffer, int len);
    int attribute_command(const uint8_t *buffer, int len);
    int header_command(const char *arg);

public:
    IecParser(IecCommandExecuter *e) : exec(e) { }
    int execute_command(const uint8_t *buffer, int len);
};

int parse_open(const char *buf, open_t& fn, bool ide64_types = false);
bool is_cbm_type(const char *type); // PRG, SEQ, USR or REL
int parse_full_path(const char *buf, filename_t& name, bool *replace, bool path_only);
int parse_dir_option(const char *buf, dir_options_t &opt);
int parse_partition_option(const char *buf, dir_options_t &opt);
const char *cbmdos_time(uint32_t dt, char *buf, bool longfmt);
const uint32_t make_fat_time(int y, int M, int d, int h, int m, int s);


#endif
