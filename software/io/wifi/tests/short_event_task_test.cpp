/*
 * short_event_task_test.cpp
 *
 * The WiFi task drops an event that is shorter than what it reads from it (wifi_event_size.h):
 * a damaged frame, or a command run from nothing and answered with its byte, which can be an
 * event code. Nothing is done for it, its buffer goes back to the UART, and the next whole
 * event is handled as usual.
 */

#include "wifi_task_test.h"

// An EVENT_CONNECTED of 8 bytes has no SSID: acted on, it would link up to whatever the
// buffer held before
TEST(WifiShortEventTask, a_short_event_is_dropped_and_its_buffer_freed)
{
    reset_world();
    world.enabled = true;
    frees = 0;
    boot({ shortened(Step(EVENT_CONNECTED), 8) });
    CHECK(wifi.getState() != eWifi_Connected, "not Connected");
    CHECK(strchr(rlog, 'U') == NULL, "no link up");
    CHECK(frees == 1, "the buffer goes back to the UART");
}

TEST(WifiShortEventTask, the_next_whole_event_is_handled)
{
    reset_world();
    world.enabled = true;
    frees = 0;
    boot({ shortened(Step(EVENT_CONNECTED), 8), Step(EVENT_CONNECTED, "Real") });
    CHECK(wifi.getState() == eWifi_Connected, "Connected by the whole event");
    CHECK(strchr(rlog, 'U') != NULL && strchr(strchr(rlog, 'U') + 1, 'U') == NULL, "one link up");
    CHECK(frees >= 2, "both buffers go back to the UART");
}
