// DOS_CMD_FILE_STAT takes the name from the command buffer, which is not cleared between
// commands. The name ends at the command length, not at whatever the previous, longer
// command left behind it (issue #1226).
#include <string>
#include "uci_test_util.h"
#include "dos.h"

int main()
{
    uci_fake::init();
    uci_fake::reset();
    uci_fake::fs_add_file("/Usb0/a.prg", pattern(10, 1));
    Cmd cd(1, DOS_CMD_CHANGE_DIR);
    cd.str("/Usb0");
    run(cd);

    Cmd stat(1, DOS_CMD_FILE_STAT);
    stat.str("a.prg");
    Result r = run_after(stat, "bytes of an earlier, longer command");
    check(r.status == "00,OK", "name_ends_at_the_command_length", r.status);

    return finish("dos_file_stat");
}
