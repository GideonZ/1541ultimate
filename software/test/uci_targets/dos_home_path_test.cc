// DOS_CMD_COPY_HOME_PATH changes to the home directory and returns the path. When that fails it
// answers as DOS_CMD_CHANGE_DIR does. It used to go on into DOS_CMD_GET_PATH, which reported
// 00,OK and the path the target already had (issue #725).
#include <string>
#include "uci_test_util.h"
#include "dos.h"

static Result command(uint8_t id, const char *text = "")
{
    Cmd c(1, id);
    c.str(text);
    int length = (int)c.buf.size();
    c.buf.resize(CMD_MAX_COMMAND_LEN, 0); // the home path is written into the command
    return dispatch(c, length);
}

static std::string data(const Result &r) { return std::string(r.reply.begin(), r.reply.end()); }

int main()
{
    uci_fake::init();
    uci_fake::reset();
    uci_fake::fs_add_dir("/Usb0");
    uci_fake::fs_add_dir("/Usb0/games");
    uci_fake::fs_add_dir("/Temp");

    command(DOS_CMD_CHANGE_DIR, "/Temp");
    HomeDirectory::home = "/Usb0/games";
    Result r = command(DOS_CMD_COPY_HOME_PATH);
    check(r.status == "00,OK" && data(r) == "/Usb0/games", "home_path_is_entered_and_returned", r.status + " " + data(r));

    command(DOS_CMD_CHANGE_DIR, "/Temp");
    HomeDirectory::home = "/Usb0/gone/";
    r = command(DOS_CMD_COPY_HOME_PATH);
    check(r.status == "83,NO SUCH DIRECTORY" && r.reply.empty(), "missing_home_path_is_an_error", r.status + " " + data(r));
    Result cd = command(DOS_CMD_CHANGE_DIR, "/Usb0/gone/");
    check(cd.status == r.status && cd.reply == r.reply, "missing_home_path_answers_as_change_dir", cd.status);
    r = command(DOS_CMD_GET_PATH);
    check(r.status == "00,OK" && data(r) == "/Temp", "the_path_stays_after_the_error", data(r));

    return finish("dos_home_path");
}
