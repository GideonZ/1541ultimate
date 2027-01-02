// UCI CTRL_CMD_PAUSE_TUNE (ControlTarget::parse_command, built with U64): the SID player
// pauses (parameter not 0) or resumes its tune, which U64Config::PauseTune mutes or opens
// in the mixer. The parameter is the byte after the command; a command without it is refused,
// also when an earlier, longer command left a byte behind it.
#include <string>
#include <string.h>
#include <stdio.h>
#include "uci_test_util.h"
#include "control_target.h"
#include "u64_config.h"

int main()
{
    uci_fake::init();
    uci_fake::reset();
    char d[200];

    U64Config configurator;
    U64Config::configurator() = &configurator;

    Cmd pause(4, CTRL_CMD_PAUSE_TUNE);
    pause.u8(1);
    Result r = run(pause);
    snprintf(d, sizeof d, "status %s, PauseTune calls %d, paused %d", r.status.c_str(), configurator.pause_calls, configurator.paused);
    check(r.status == "00,OK" && configurator.pause_calls == 1 && configurator.paused, "pause_tune_pauses", d);

    Cmd resume(4, CTRL_CMD_PAUSE_TUNE);
    resume.u8(0);
    r = run(resume);
    snprintf(d, sizeof d, "status %s, PauseTune calls %d, paused %d", r.status.c_str(), configurator.pause_calls, configurator.paused);
    check(r.status == "00,OK" && configurator.pause_calls == 2 && !configurator.paused, "pause_tune_resumes", d);

    Cmd any(4, CTRL_CMD_PAUSE_TUNE);
    any.u8(0x80);
    r = run(any);
    snprintf(d, sizeof d, "status %s, paused %d", r.status.c_str(), configurator.paused);
    check(r.status == "00,OK" && configurator.paused, "pause_tune_pauses_for_any_parameter_but_0", d);

    Cmd none(4, CTRL_CMD_PAUSE_TUNE);
    r = run_after(none, "\x04\x60\x01");
    snprintf(d, sizeof d, "status %s, PauseTune calls %d", r.status.c_str(), configurator.pause_calls);
    check(r.status == "81,INVALID PARAMS" && configurator.pause_calls == 3, "pause_tune_needs_its_parameter", d);

    U64Config::configurator() = 0;
    Cmd early(4, CTRL_CMD_PAUSE_TUNE);
    early.u8(1);
    r = run(early);
    snprintf(d, sizeof d, "status %s, PauseTune calls %d", r.status.c_str(), configurator.pause_calls);
    check(r.status != "00,OK" && configurator.pause_calls == 3, "pause_tune_without_a_configurator_does_nothing", d);

    printf("u64 pause tune: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
