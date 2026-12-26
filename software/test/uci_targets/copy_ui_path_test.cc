// COPY_UI_PATH ($15) of the UCI DOS target: the DOS path becomes the directory
// the file browser was in when it launched the running program, and the reply
// is that path like GET_PATH. With no such launch (none yet, a C64 reset since,
// a launch that did not come from the browser) the reply is 88 and the path is
// left alone. The browser's capture is simulated with the launch_path module
// calls its launch code makes.
#include <string>
#include <stdio.h>
#include <string.h>
#include "uci_test_util.h"
#include "dos.h"
#include "launch_path.h"
#include "launch_path_policy.h"

static std::string path_of(uint8_t target)
{
    Cmd g(target, DOS_CMD_GET_PATH);
    Result r = run(g);
    return std::string((const char *)r.reply.data(), r.reply.size());
}

// The firmware's command buffer is CMD_MAX_COMMAND_LEN long; the command carries no
// parameters, the answer is written behind its two bytes.
static Result run_ui(Cmd &c)
{
    int length = (int)c.buf.size();
    c.buf.resize(length + LAUNCH_PATH_MAX + 8, 0);
    return dispatch(c, length);
}

static void setup(void)
{
    uci_fake::reset();
    uci_fake::fs_add_dir("/Usb0/games");
    uci_fake::fs_add_dir("/Usb0/other");
    launch_path_clear();
    Cmd cd(1, DOS_CMD_CHANGE_DIR); cd.str("/Usb0/other");
    run(cd);
}

static void t_after_browser_launch(void)
{
    setup();
    launch_path_set("/Usb0/games");
    Cmd c(1, DOS_CMD_COPY_UI_PATH);
    Result r = run_ui(c);
    std::string data((const char *)r.reply.data(), r.reply.size());
    check(r.status == "00,OK" && data == "/Usb0/games" && path_of(1) == "/Usb0/games",
          "copy_ui_path_after_browser_launch", r.status + " '" + data + "' get_path '" + path_of(1) + "'");
}

static void t_no_launch(void)
{
    setup();
    Cmd c(1, DOS_CMD_COPY_UI_PATH);
    Result r = run_ui(c);
    check(r.status.compare(0, 2, "88") == 0 && r.reply.empty() && path_of(1) == "/Usb0/other",
          "copy_ui_path_without_launch_is_no_information", r.status + " path '" + path_of(1) + "'");
}

static void t_reset_after_launch(void)
{
    setup();
    launch_path_set("/Usb0/games");
    launch_path_note_reset();
    Cmd c(1, DOS_CMD_COPY_UI_PATH);
    Result r = run_ui(c);
    check(r.status.compare(0, 2, "88") == 0 && r.reply.empty() && path_of(1) == "/Usb0/other",
          "copy_ui_path_after_a_reset_is_no_information", r.status + " path '" + path_of(1) + "'");
}

static void t_reset_before_capture(void)
{
    // the browser's launch resets the C64 itself, before its capture
    setup();
    launch_path_note_reset();
    launch_path_set("/Usb0/games");
    Cmd c(1, DOS_CMD_COPY_UI_PATH);
    Result r = run_ui(c);
    check(r.status == "00,OK" && path_of(1) == "/Usb0/games",
          "copy_ui_path_survives_the_reset_of_its_own_launch", r.status + " path '" + path_of(1) + "'");
}

static void t_other_launch(void)
{
    setup();
    launch_path_set("/Usb0/games");
    launch_path_clear();
    Cmd c(1, DOS_CMD_COPY_UI_PATH);
    Result r = run_ui(c);
    check(r.status.compare(0, 2, "88") == 0 && r.reply.empty() && path_of(1) == "/Usb0/other",
          "copy_ui_path_after_a_non_browser_launch_is_no_information", r.status + " path '" + path_of(1) + "'");
}

static void t_both_dos_targets(void)
{
    setup();
    Cmd cd2(2, DOS_CMD_CHANGE_DIR); cd2.str("/Usb0/other");
    run(cd2);
    launch_path_set("/Usb0/games");
    Cmd c1(1, DOS_CMD_COPY_UI_PATH);
    Cmd c2(2, DOS_CMD_COPY_UI_PATH);
    Result r1 = run_ui(c1), r2 = run_ui(c2);
    check(r1.status == "00,OK" && r2.status == "00,OK" && path_of(1) == "/Usb0/games" && path_of(2) == "/Usb0/games",
          "copy_ui_path_is_seen_by_both_dos_targets", r1.status + " / " + r2.status);
}

static void t_directory_gone(void)
{
    // the captured directory no longer exists: the cd error is the reply, the path stays
    setup();
    launch_path_set("/Usb0/vanished");
    Cmd c(1, DOS_CMD_COPY_UI_PATH);
    Result r = run_ui(c);
    check(r.status.compare(0, 2, "83") == 0 && path_of(1) == "/Usb0/other",
          "copy_ui_path_to_a_vanished_directory_reports_it", r.status + " path '" + path_of(1) + "'");
}

// ---- what C64_Subsys::executeCommand does around each command (launch_path_policy.h),
// with the command ids of the real c64.h ----

// a launch as the subsystem runs it: clear, the launch (its reset is counted), capture
static void launch(int function_id, bool from_browser, const char *browser_path, bool ok = true, bool resets = true)
{
    launch_path_before_command(function_id);
    if (resets) launch_path_note_reset();
    launch_path_after_command(function_id, from_browser, browser_path, ok);
}

static std::string ui_status(void)
{
    Cmd c(1, DOS_CMD_COPY_UI_PATH);
    return run_ui(c).status.substr(0, 2);
}

static void t_policy(void)
{
    const int browser_ids[] = { C64_DMA_LOAD, C64_DMA_LOAD_MNT, C64_DMA_LOAD_RAW, C64_DRIVE_LOAD };
    bool ok = true;
    std::string detail;
    for (size_t i = 0; i < sizeof(browser_ids) / sizeof(browser_ids[0]); i++) {
        setup();
        launch(browser_ids[i], true, "/Usb0/games");
        std::string st = ui_status();
        if (st != "00" || path_of(1) != "/Usb0/games") { ok = false; detail += " id " + std::to_string(browser_ids[i]) + ":" + st; }
    }
    check(ok, "policy_browser_launch_is_captured_after_its_own_reset", detail);

    // every other way to start a program, or to put one into memory, ends the capture
    const int other_ids[] = { C64_START_CART, C64_DMA_BUFFER, C64_DMA_LOAD, C64_DMA_LOAD_RAW,
                              C64_DRIVE_LOAD, MENU_C64_POWEROFF };
    ok = true; detail = "";
    for (size_t i = 0; i < sizeof(other_ids) / sizeof(other_ids[0]); i++) {
        setup();
        launch(C64_DMA_LOAD, true, "/Usb0/games");
        launch(other_ids[i], false, "", true, other_ids[i] == C64_START_CART || other_ids[i] == C64_DMA_LOAD);
        std::string st = ui_status();
        if (st != "88") { ok = false; detail += " id " + std::to_string(other_ids[i]) + ":" + st; }
    }
    check(ok, "policy_non_browser_launch_clears", detail);

    // a launch without a reset (buffer DMA) clears too, with no reset to rely on
    setup();
    launch(C64_DMA_LOAD, true, "/Usb0/games");
    launch(C64_DMA_BUFFER, false, "", true, false);
    check(ui_status() == "88", "policy_dma_without_reset_clears", ui_status());

    // plain memory writes, reads and stops are no launch: the capture stays
    const int neutral_ids[] = { C64_DMA_RAW_WRITE, C64_DMA_RAW_READ, C64_STOP_COMMAND, C64_PUSH_BUTTON };
    ok = true; detail = "";
    for (size_t i = 0; i < sizeof(neutral_ids) / sizeof(neutral_ids[0]); i++) {
        setup();
        launch(C64_DMA_LOAD, true, "/Usb0/games");
        launch(neutral_ids[i], false, "", true, false);
        std::string st = ui_status();
        if (st != "00") { ok = false; detail += " id " + std::to_string(neutral_ids[i]) + ":" + st; }
    }
    check(ok, "policy_memory_writes_and_reads_do_not_clear", detail);

    setup();
    launch(C64_DMA_LOAD, true, "/Usb0/games", false);
    check(ui_status() == "88", "policy_failed_launch_is_not_captured", ui_status());

    // the browser's tape or CRT launch has a user interface but names no directory
    setup();
    launch(C64_DRIVE_LOAD, true, "");
    check(ui_status() == "88", "policy_launch_without_a_browser_directory_is_not_captured", ui_status());

    // a command that is no launch leaves the capture alone and never makes one
    setup();
    launch(C64_DMA_LOAD, true, "/Usb0/games");
    launch_path_before_command(MENU_C64_PAUSE);
    launch_path_after_command(MENU_C64_PAUSE, true, "/Usb0/other", true);
    check(ui_status() == "00" && path_of(1) == "/Usb0/games", "policy_other_commands_leave_the_capture", ui_status());
    setup();
    launch_path_after_command(MENU_C64_RESET, true, "/Usb0/games", true);
    check(ui_status() == "88", "policy_other_commands_capture_nothing", ui_status());

    // a program started from inside an image: the directory that holds the (outermost) image
    {
        uci_fake::reset();
        uci_fake::fs_add_dir("/USB1/games");
        uci_fake::fs_add_file("/USB1/games/disk.d64", pattern(10, 1));
        uci_fake::fs_add_file("/USB1/root.d81", pattern(10, 2));
        uci_fake::fs_add_dir("/USB1/dir.d64/sub");
        struct { const char *browser_path; const char *expect; const char *name; } rows[] = {
            { "/USB1/games/disk.d64",           "/USB1/games", "policy_inside_image_gives_the_holding_directory" },
            { "/USB1/games/disk.d64/",          "/USB1/games", "policy_inside_image_with_trailing_slash" },
            { "/USB1/games/disk.d64/sub/in.d64","/USB1/games", "policy_nested_in_image_gives_the_outermost_holding_directory" },
            { "/USB1/root.d81/PART1",           "/USB1",       "policy_image_at_the_root_of_a_medium" },
            { "/USB1/games",                    "/USB1/games", "policy_plain_directory_is_unchanged" },
            { "/USB1/dir.d64/sub",              "/USB1/dir.d64/sub", "policy_directory_named_like_an_image_is_not_trimmed" },
        };
        for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
            launch_path_clear();
            launch(C64_DMA_LOAD_MNT, true, rows[i].browser_path);
            char got[LAUNCH_PATH_MAX] = "";
            bool have = launch_path_get(got, sizeof(got));
            check(have && !strcmp(got, rows[i].expect), rows[i].name, std::string(have ? got : "(none)"));
        }
        // the browser's path was looked up, not guessed from a name: a missing component keeps the path
        uci_fake::reset();
        launch_path_clear();
        launch(C64_DMA_LOAD, true, "/USB1/nothere/x.d64");
        char got[LAUNCH_PATH_MAX] = "";
        check(launch_path_get(got, sizeof(got)) && !strcmp(got, "/USB1/nothere/x.d64"), "policy_unknown_component_keeps_the_path", got);
    }

    // a reset after the capture ends it; the capture is the browser's last word
    setup();
    launch(C64_DMA_LOAD, true, "/Usb0/games");
    launch_path_note_reset();
    check(ui_status() == "88", "policy_reset_after_the_launch_ends_it", ui_status());
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    uci_fake::init();
    t_after_browser_launch();
    t_no_launch();
    t_reset_after_launch();
    t_reset_before_capture();
    t_other_launch();
    t_both_dos_targets();
    t_directory_gone();
    t_policy();
    return finish("copy_ui_path");
}
