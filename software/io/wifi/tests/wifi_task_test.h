/*
 * wifi_task_test.h
 *
 * The scripted world of the WiFi application host test (wifi_task_stubs.cpp) as a case file
 * sees it. A case boots the WiFi task (WiFi :: RunModeThread, cut out of wifi.cc as it is)
 * with the module found, feeds it the events of a script in order, and looks at the log of
 * what the task did and at its state. The task runs until it waits for an event that does
 * not come. Built for U64=1, the U2+L (U64 not defined) and U64=2; a case that is for
 * some of them says so with #if.
 *
 * Log letters: d detect, m get MAC, O radio off asked (CMD_WIFI_DISABLE), N radio on asked
 * (CMD_WIFI_ENABLE), Q connection state asked, s netstack start, U link up, u link down,
 * C scan, A application stopped, B application started, M modem taken over, V modem given
 * back (CMD_MODEM_OFF), F module held
 * off, D/E U2+L module detection and run mode, ! a message to the user.
 */

#ifndef WIFI_TASK_TEST_H_
#define WIFI_TASK_TEST_H_

#include <initializer_list>
#include "../../usb/tests/host_test/host_test.h"
#include "wifi_task_env.h"

// What the case sets before it boots the task
struct World {
    bool enabled;         // "WiFi Enabled" as stored
    int disable_answer;   // the module's answer to a radio off (0: queued; 0x106: no switch)
    int disable_answer_later; // when nonzero: the answer to every radio off after the first of a boot
    int enable_answer;    // and to a radio on
    int enable_answer_n;  // when > 0: only that many radio on requests get enable_answer, the later ones 0
    uint8_t link;         // what the module says to the connection query
    int voltages_result;  // wifi_get_voltages()'s answer (U64=2)
    uint16_t voltages_vbus;
    bool keep_switch;     // the next boot keeps the radio switch state (once)
    int connect_result;   // what the module answers to a connect request (esp_err)
    bool connect_noreply; // the module does not answer it
    bool joined_before_reply; // the module reports EVENT_CONNECTED before its answer arrives
    bool no_tx_buffer;    // the UART has no buffer for a request
    bool loopback_fails;  // the task's queue refuses an event of its own
    int loopback_room;    // when > 0: that many more events of its own fit, then the queue is full
    const char *pick_ssid; // the AP the user picks from the list (see pick())
    int pick_auth;         // and whether it wants a password
    uint8_t pick_bssid[6]; // its BSSID and channel in the list
    uint8_t pick_channel;
    const char *password;  // what the user types in the password box
    int popup_answer;      // BUTTON_YES or BUTTON_NO, to "WiFi is disabled. Enable it?"
    TickType_t popup_ticks; // how long the user takes to answer it
    void (*during_disable)(void); // done by another task while the next radio off waits for its answer
    void (*after_read)(void);     // done by another task right after the WiFi task next reads "WiFi Enabled"
};
extern World world;
void reset_world(void); // every case starts with it

extern int saves;          // how often the WiFi settings were written
extern bool saved_enabled; // "WiFi Enabled" as written
extern char rlog[256];     // what the task did, one letter each
extern int frees;          // buffers given back to the UART
extern int popups;         // how often the user was asked
extern char messages[256]; // what the user was told, one message per line
extern const char *ended;  // why the task stopped running ("asking at intervals": the script
                           // is done, and the task waited QUIET_TICKS with only bounded waits)
#define QUIET_TICKS pdMS_TO_TICKS(5 * 60 * 1000)
extern TickType_t now;     // the task's clock, in ticks
extern int first_wait_state; // the task's state when it first waits for an event
extern TickType_t waited;  // the ticks the task waited for events that did not come
extern WiFi wifi;
extern NetworkLWIP_WiFi net;
extern TickType_t timed_waits[8]; // the bounded waits the task asked for, in order
extern int timed_waits_n;
extern TickType_t message_at;     // the clock when the last message was posted
extern int requests;       // requests that went to the module (connect)
extern command_buf_t request; // the last one, as it went out
extern int string_box_result; // what the password box returns: <= 0 is a cancel
extern int ap_refreshes;   // how often an open AP list was told to refresh
extern int aps_at_refresh; // the APs in the list at the last refresh

// A step of the script: an event of the module, or an action of the user (ACT), run when
// the task reaches it in its queue, as the user interface task would run it at that time
struct Step {
    int code;
    const char *ssid;
    int reason;
    void (*act)(void);
    TickType_t delay; // the ticks the task has waited when this one comes
    int size;         // the size the frame arrives with, when not the whole event (see shortened())
    Step(int c) : code(c), ssid(NULL), reason(-1), act(NULL), delay(0), size(-1) {}
    Step(int c, const char *s) : code(c), ssid(s), reason(-1), act(NULL), delay(0), size(-1) {}
    Step(void (*a)(void)) : code(0), ssid(NULL), reason(-1), act(a), delay(0), size(-1) {}
};
// EVENT_DISCONNECTED with the reason (the module's wifi_event_sta_disconnected_t.reason);
// Step(EVENT_DISCONNECTED) is the bare header of a module that does not tell
static inline Step disconnected(int reason) { Step s(EVENT_DISCONNECTED); s.reason = reason; return s; }
// The step comes only after the task has waited this long for an event; one that waits less
// than that, gets nothing
static inline Step late(Step s, TickType_t ticks) { s.delay = ticks; return s; }
// The event arrives as a frame of this many bytes (a damaged frame, or a command answered with its byte)
static inline Step shortened(Step s, int bytes) { s.size = bytes; return s; }

// Starts the WiFi task with the module found, and these steps in order
void boot(std::initializer_list<Step> steps);
const char *after(char c);
// Outside a script: how many events with this code wait in the task's queue (the task's own,
// queued since); the queue is emptied
int take_queued(int code);

// The user picks world.pick_ssid in the AP list (BrowsableWifiAP :: connect_ap, which runs
// in the user interface task); as a step of a script, when the task reaches it
void pick(void); // the log after the first occurrence of c

// The case's check: a failure says what was expected and what the task did
void check_failed(const char *what, const char *file, int line);
#define CHECK(cond, what) do { if (!(cond)) check_failed(what, __FILE__, __LINE__); } while (0)

#endif /* WIFI_TASK_TEST_H_ */
