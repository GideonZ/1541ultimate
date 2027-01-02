// This file defines the common functions used in the updaters
#include "prog_flash.h"
#include <stdio.h>
#include "itu.h"
#include "host.h"
#include "c64.h"
#include "c64_crt.h"
#include "screen.h"
#include "keyboard.h"
#include "stream.h"
#include "stream_uart.h"
#include "host_stream.h"
#include "dump_hex.h"
#include "u2p.h"
#include "rtc.h"
#include "userinterface.h"
#include "s25fl_l_flash.h"
#include "u64.h"
#include "overlay.h"
#include "filemanager.h"
#include "init_function.h"
#include "blockdev_flash.h"
#if U64 == 2
    #include "wifi_cmd.h"
#endif
#include "update_options.h"

static Screen *screen;
static UserInterface *user_interface;

// What the application asked for, when it started this updater for an
// unattended update; see update_options.h. Nothing is set when a user started
// it, or an application that does not know about the options.
static volatile t_update_options update_options __attribute__((used)) =
    { UPDATE_OPTIONS_MARKER_INIT, UPDATE_OPTIONS_UNSET_INIT };

static uint32_t update_flags()
{
    uint32_t flags = update_options.flags;
    if (!update_options_valid(flags, update_options.flags_inverted) || !(flags & UPDATE_UNATTENDED)) {
        return 0;
    }
    return flags;
}

static bool unattended()
{
    return update_flags() != 0;
}

// A question that takes Yes or No. Unattended, nobody is asked and the answer
// is `unattended_answer`.
static bool ask(const char *question, bool unattended_answer)
{
    if (unattended()) {
        console_print(screen, "%s %s\n", question, unattended_answer ? "Yes" : "No");
        return unattended_answer;
    }
    return user_interface->popup(question, BUTTON_YES | BUTTON_NO) == BUTTON_YES;
}

// A message that waits for a key. Unattended, it goes to the screen and the
// update carries on.
static void notify(const char *message)
{
    if (unattended()) {
        console_print(screen, "%s\n", message);
    } else {
        user_interface->popup(message, BUTTON_OK);
    }
}

#ifndef HTML_DIRECTORY
#define HTML_DIRECTORY "/flash/html"
#endif

int calc_checksum(uint8_t *buffer, uint8_t *buffer_end)
{
    int check = 0;
    int b;
    while(buffer != buffer_end) {
        b = (int)*buffer;
        if(check < 0)
            check = check ^ 0x801618D5; // makes it positive! ;)
        check <<= 1;
        check += b;
        buffer++;
    }
    return check;
}

const uint8_t orig_kernal[] = {
        0x85, 0x56, 0x20, 0x0f, 0xbc, 0xa5, 0x61, 0xc9, 0x88, 0x90, 0x03, 0x20, 0xd4, 0xba, 0x20, 0xcc
};

static void turn_off()
{
#if U64 == 1
    console_print(screen, "\n\033\022Turning OFF machine in 5 seconds....\n");

    wait_ms(5000);
    U64_POWER_REG = 0x2B;
    U64_POWER_REG = 0xB2;
    U64_POWER_REG = 0x2B;
    U64_POWER_REG = 0xB2;
    console_print(screen, "You shouldn't see this!\n");
#elif U64 == 2
    console_print(screen, "\n\033\022Turning OFF machine in 5 seconds....\n");

    wait_ms(5000);
    wifi_machine_off();
    wait_ms(1000);
    console_print(screen, "You shouldn't see this!\n");
#else
    console_print(screen, "\nPLEASE TURN OFF YOUR MACHINE.\n");
#endif

    while(1)
        ;
}

// Ends an update that cannot go on. With a user, the message waits for a key
// and the machine turns off. Unattended, the machine stays on with the message
// on the screen, because that is all there is to tell anyone what happened.
static void fail(const char *message)
{
    if (unattended()) {
        console_print(screen, "\n\033\022%s\nThe update has stopped here.\n", message);
        while(1)
            ;
    }
    user_interface->popup(message, BUTTON_OK);
    turn_off();
}

// The end of an update that ran through. The Ultimate 64-II restarts, which
// also leaves "on" behind as the last power state in its control module. The
// other products have no way to restart themselves and end as they did.
static void finish()
{
#if U64 == 2
    console_print(screen, "\n\033\022Restarting machine in 5 seconds....\n");
    wait_ms(5000);
    if (wifi_machine_reboot() == 0) {
        wait_ms(8000); // off after one second, on again two seconds later
    }
    console_print(screen, "The machine did not restart.\n");
#endif
    turn_off();
}

// Unattended, the configuration is reset only when that was asked for, also by
// an updater that is built to ask nothing: with it go the network settings and
// the network password.
static void reset_config(Flash *fl)
{
    if (unattended() && !(update_flags() & UPDATE_RESET_CONFIG)) {
        console_print(screen, "Reset Configuration? No\n");
        return;
    }
#if SILENT
#else
    if (ask("Reset Configuration? (Recommended)", true))
#endif
    {
        int num = fl->get_number_of_config_pages();
        for (int i=0; i < num; i++) {
            fl->clear_config_page(i);
        }
    }
}

static bool original_kernal_found(Flash *flash, int addr)
{
    uint8_t buffer[16];
    flash->read_linear_addr(addr, 16, buffer);
    return (memcmp(buffer, orig_kernal, 16) == 0);
}

static void create_dir(const char *name)
{
    FileManager *fm = FileManager :: getFileManager();
    FRESULT fres = fm->create_dir(name);
    console_print(screen, "Creating '%s': %s\n", name, FileSystem :: get_error_string(fres));
}

static FRESULT write_flash_file(const char *name, uint8_t *data, int length)
{
    File *f;
    uint32_t dummy;
    FileManager *fm = FileManager :: getFileManager();
    FRESULT fres = fm->fopen(ROMS_DIRECTORY, name, FA_CREATE_ALWAYS | FA_WRITE, &f);
    if (fres == FR_OK) {
        fres = f->write(data, length, &dummy);
        console_print(screen, "Writing %s to /flash: %s\n", name, FileSystem :: get_error_string(fres));
        fm->fclose(f);
    }
    if (fres != FR_OK) {
        fail("Failed to write essentials. Abort!");
    }
    return fres;
}

static FRESULT write_html_file(const char *name, const char *data, int length)
{
    File *f;
    uint32_t dummy;
    FileManager *fm = FileManager :: getFileManager();
    FRESULT fres = fm->fopen(HTML_DIRECTORY, name, FA_CREATE_ALWAYS | FA_WRITE, &f);
    if (fres == FR_OK) {
        fres = f->write(data, length, &dummy);
        console_print(screen, "Writing %s to /flash: %s\n", name, FileSystem :: get_error_string(fres));
        fm->fclose(f);
    }
    return fres;
}

// Default tokenizer loader and profile, installed next to index.html.
extern const char _special_js_start[];
extern const char _special_js_end[1];
extern const char _cbm_prg_studio_js_start[];
extern const char _cbm_prg_studio_js_end[1];

static FRESULT write_tokenizer_files()
{
    FRESULT loader = write_html_file("special.js", _special_js_start, (int)_special_js_end - (int)_special_js_start);
    FRESULT profile = write_html_file("cbm_prg_studio.js", _cbm_prg_studio_js_start, (int)_cbm_prg_studio_js_end - (int)_cbm_prg_studio_js_start);
    return (loader != FR_OK) ? loader : profile;
}

extern const char _api_html_start[];
extern const char _api_html_end[1];

// The API explorer and the OpenAPI document it reads, written next to index.html
// so the device serves its own contract at /openapi.yaml. The document differs per
// product family, so the caller passes the one this updater carries.
static FRESULT write_api_files(const char *spec_start, const char *spec_end)
{
    FRESULT page = write_html_file("api.html", _api_html_start, (int)_api_html_end - (int)_api_html_start);
    FRESULT spec = write_html_file("openapi.yaml", spec_start, (int)spec_end - (int)spec_start);
    return (page != FR_OK) ? page : spec;
}

static void copy_flash_binary(Flash *flash, uint32_t addr, uint32_t len, const char *fn)
{
    uint8_t *buffer = new uint8_t[len];
    flash->read_linear_addr(addr, len, buffer);
    FileManager *fm = FileManager :: getFileManager();
    console_print(screen, "Saving %s to /flash..\n", fn);
    fm->save_file(false, ROMS_DIRECTORY, fn, buffer, len, NULL);
}

static FRESULT check_flashdisk_empty()
{
    FileManager *fm = FileManager :: getFileManager();
    Path p;
    p.cd("/flash");
    IndexedList<FileInfo *> dir(16, NULL);
    FRESULT fres = fm->get_directory(&p, dir, NULL);
    if (fres != FR_OK) {
        return fres;
    }
    if (dir.get_elements() > 0) {
        return FR_DIR_NOT_EMPTY;
    }
    return FR_NO_FILE;
}

static uint32_t print_free_flash_blocks()
{
    FileManager *fm = FileManager :: getFileManager();
    Path p;
    p.cd("/flash");
    uint32_t free = 0, cs = 0;
    fm->get_free(&p, free, cs);
    console_print(screen, "\e5%d Flash Blocks Free\e?\n", free);
    return free;
}

static void clear_field(void)
{
    // The price we pay for not using a window to draw on
    for(int y=2; y<screen->get_size_y()-2;y++) {
        screen->move_cursor(0, y);
        screen->output_fixed_length("", 0, screen->get_size_x());
    }
    screen->move_cursor(0, 2);
}

static void setup(const char *title)
{
    printf(title);
    InitFunction::executeAll();
    init_flash_disk();

    Flash *flash = get_flash();
    GenericHost *host = 0;
    Stream *stream = new Stream_UART;

    C64 *c64 = C64 :: getMachine();

    if (c64->exists()) {
        host = c64;
    } else {
        host = new HostStream(stream);
    }
    screen = host->getScreen();

    user_interface = new UserInterface(title, false);
    user_interface->init(host);
    host->take_ownership(user_interface);
    user_interface->appear();
    screen->move_cursor(0, 2);

    char time_buffer[32];
    console_print(screen, "%s ", rtc.get_long_date(time_buffer, 32));
    console_print(screen, "%s\n", rtc.get_time_string(time_buffer, 32));
}

static void check_flash_disk()
{
    InitFunction :: executeAll();

    screen->move_cursor(0, 16);
    uint32_t free = print_free_flash_blocks();

#if SILENT
    FRESULT flashdisk = FR_NO_FILE;
#else
    FRESULT flashdisk = check_flashdisk_empty();
#endif

    switch(flashdisk) {
        case FR_NO_FILE: // the only case we don't need to do anything
            break;
        case FR_DIR_NOT_EMPTY: // it may be OKAY, but we can ask the user if they want to reformat it
            if (ask("Reformat Flash Disk?", (update_flags() & UPDATE_REFORMAT_FLASH) != 0)) {
                console_print(screen, "\e7Formatting...\n");
                reformat_flash_disk();
                free = print_free_flash_blocks();
            }
            break;
        default:
            if (ask("Error reading Flash Disk. Format?", (update_flags() & UPDATE_REFORMAT_FLASH) != 0)) {
                console_print(screen, "\e7Formatting...\n");
                reformat_flash_disk();
                free = print_free_flash_blocks();
            } else if (unattended()) {
                fail("Error reading Flash Disk, and it was to be kept.");
            }
    }
    if (free == 0) {
        fail("Problem with Flash.. Abort!");
    }
}

static void write_protect(Flash *flash, int kilobytes)
{
    console_print(screen, "\nConfiguring Flash write protection..\n");
    flash->protect_configure(kilobytes);
    flash->protect_enable();
    console_print(screen, "Done!                            \n");
}
