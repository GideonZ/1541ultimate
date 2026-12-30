/*
 * The UCI Server's deferred reply (command_defer), against a model of the gateware in
 * fpga/io/command_interface/vhdl_source/command_protocol.vhd. The test plays the C64, the
 * UCI Server task (one queue item at a time) and the target's own task.
 */
#include "command_intf.h"
#include "launch_path.h"

#include <stdio.h>
#include <string.h>

extern "C" BaseType_t command_interface_irq(void);
extern "C" void ResetInterruptHandlerCmdIf(void);
extern "C" void outbyte(int c);

static int checks = 0;
static int failures = 0;
static const char *current = "";

#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s: %s (line %d)\n", current, #cond, __LINE__); } } while (0)

// --- the gateware -------------------------------------------------------------------

// Buffer layout of the model, in bytes from the start of the command interface RAM.
#define CMD_START  0x000
#define RESP_START 0x380
#define STAT_START 0x700

static struct Gateware {
    uint8_t memory[0x1000];     // registers, then the 2K RAM at 0x800
    uint8_t slot_base, slot_enable;
    int state;                  // slot_status(5 downto 4)
    uint8_t handshake_in;       // slot_status(2 downto 0)
    bool error_busy;
    uint8_t irq_mask;
    int command_length, response_length, status_length, response_read;
    int idle_validates;         // VALIDATE written while the state was 00
    bool hold_irq;              // the C64 acts, and the ISR has not run yet
    bool in_irq;
    int irq_entries;            // times the ISR was entered
    int case_irq_entries;       // the same, since the case began; bounded
    int accept_after;           // -1: off. The C64 accepts the next validated block after
    bool accept_counting;       // this many more register accesses of the server
    void (*c64_watch)(void);    // a C64 program that watches $DF1C between the server's steps
    bool c64_acting;
} gw;

// The C64 runs beside the server: it can act after any register access.
static void c64_turn(bool validated);

#define IRQ_ENTRY_LIMIT 100

// The console, which no interrupt handler may write: it can block, or enable interrupts.
static int irq_console_writes = 0;

extern "C" void outbyte(int c)
{
    if (gw.in_irq) {
        irq_console_writes++;
    }
    putchar(c);
}

uint8_t *uci_model_memory(void) { return gw.memory; }

static void gw_irq(void)
{
    // io_irq <= '1' when (handshake_in and not irq_mask) /= "000"
    // A level: the ISR is entered again for as long as it holds. A critical section keeps
    // it out until it is left. The bound ends a spin, in the ISR or between it and the
    // server, and fails the case.
    while (!gw.hold_irq && !gw.in_irq && !*host_rtos_critical_depth() &&
           (gw.handshake_in & ~gw.irq_mask & 7)) {
        if (gw.case_irq_entries >= IRQ_ENTRY_LIMIT) {
            if (gw.case_irq_entries++ == IRQ_ENTRY_LIMIT) {
                failures++;
                printf("FAIL %s: the interrupt was entered %d times\n", current, IRQ_ENTRY_LIMIT);
            }
            break;
        }
        gw.case_irq_entries++;
        gw.in_irq = true;
        gw.irq_entries++;
        command_interface_irq();
        gw.in_irq = false;
    }
}

static uint8_t gateware_read(int reg)
{
    switch (reg) {
    case 0x0: return gw.slot_base;
    case 0x1: return gw.slot_enable;
    case 0x2: return (uint8_t)(gw.state << 4);
    case 0x3: return (uint8_t)((gw.state << 4) | (gw.error_busy ? 8 : 0) | gw.handshake_in);
    case 0x4: return CMD_START / 8;
    case 0x5: return (RESP_START - 1) / 8;
    case 0x6: return RESP_START / 8;
    case 0x7: return (STAT_START - 1) / 8;
    case 0x8: return STAT_START / 8;
    case 0x9: return 0xFF;
    case 0xA: return 0;
    case 0xB: return gw.irq_mask;
    case 0xC: return (uint8_t)(RESP_START + gw.response_read);
    case 0xD: return (uint8_t)((RESP_START + gw.response_read) >> 8);
    case 0xE: return (uint8_t)gw.command_length;
    case 0xF: return (uint8_t)(gw.command_length >> 8);
    }
    return 0xFF;
}

uint8_t uci_model_read(int reg)
{
    uint8_t value = gateware_read(reg);
    c64_turn(false);
    return value;
}

// One write is one clock: every bit of it has taken effect before the C64 can see any.
void uci_model_write(int reg, uint8_t value)
{
    switch (reg) {
    case 0x0: gw.slot_base = value; break;
    case 0x1: gw.slot_enable = value; break;
    case 0x2: // c_cif_io_handshake_out
        if (value & 0x01) { gw.handshake_in &= ~1; gw.command_length = 0; }
        if (value & 0x02) { gw.handshake_in &= ~2; }
        if (value & 0x04) { gw.handshake_in &= ~4; }
        if (value & 0x10) {
            if (gw.state == 0) {
                gw.idle_validates++;
            }
            gw.state = 2 | ((value & 0x20) ? 1 : 0);
            gw.response_read = 0;
        }
        if (value & 0x80) { gw.state = 0; gw.response_read = 0; }
        break;
    case 0x4: gw.irq_mask |= value & 7; break;
    case 0x5: gw.irq_mask &= ~value & 7; break;
    case 0xA: gw.status_length = value; break;
    case 0xB: gw.irq_mask = value & 7; break;
    case 0xC: gw.response_length = (gw.response_length & 0x700) | value; gw.response_read = 0; break;
    case 0xD: gw.response_length = (gw.response_length & 0xFF) | ((value & 7) << 8); break;
    }
    gw_irq();
    c64_turn(reg == 0x2 && (value & 0x10));
}

// --- the C64 --------------------------------------------------------------------------

static void c64_push(const uint8_t *command, int length)
{
    memcpy(gw.memory + 0x800 + CMD_START, command, length);
    gw.command_length = length;
    if (gw.state == 0) { // slot_req.data(0)='1'
        gw.state = 1;
        gw.handshake_in |= 1;
    } else {
        gw.error_busy = true;
    }
    gw_irq();
}

static void c64_abort(void)
{
    gw.handshake_in |= 4;
    gw_irq();
}

static void c64_accept(void)
{
    if (gw.state & 2) { // slot_req.data(1)='1' and state(1)='1'
        gw.handshake_in = (gw.handshake_in & ~2) | ((gw.state & 1) ? 2 : 0);
        gw.state &= ~2;
    }
    gw_irq();
}

static void c64_turn(bool validated)
{
    if (gw.in_irq || gw.c64_acting) {
        return;
    }
    gw.c64_acting = true;
    if (validated && gw.accept_after >= 0) {
        gw.accept_counting = true;
    }
    if (gw.accept_counting && (gw.accept_after-- == 0)) {
        gw.accept_counting = false;
        c64_accept();
    }
    if (gw.c64_watch) {
        gw.c64_watch();
    }
    gw.c64_acting = false;
}

static void c64_reset(void)
{
    ResetInterruptHandlerCmdIf(); // the gateware itself is not reset
}

static bool response_is(const char *text)
{
    int length = (int)strlen(text);
    return (gw.state & 2) && (gw.response_length == length) &&
           !memcmp(gw.memory + 0x800 + RESP_START, text, length);
}

// --- the UCI Server task ----------------------------------------------------------------

static void run_server(void)
{
    uint8_t item;
    while (xQueueReceive(cmd_if.queue, &item, 0) == pdTRUE) {
        cmd_if.handle_event(item);
    }
}

static void fill_queue(uint8_t item)
{
    while (xQueueSend(cmd_if.queue, &item, 0) == pdTRUE) {
    }
}

// --- a target that defers -----------------------------------------------------------

static Message c_reply_now  = { 3, true, (uint8_t *)"NOW" };
static Message c_reply_late = { 4, true, (uint8_t *)"LATE" };
static Message c_reply_part = { 4, false, (uint8_t *)"PART" };
static Message c_reply_mid[] = { { 4, false, (uint8_t *)"MID1" }, { 4, false, (uint8_t *)"MID2" } };
static Message c_reply_end  = { 3, true, (uint8_t *)"END" };

class FakeTarget : public CommandTarget
{
public:
    bool defer_next;
    bool finish_at_once;
    uint32_t ticket;
    int parses, aborts, resets, replies;
    int parts, more_requests; // blocks of a reply that come before its last one
    UBaseType_t parse_priority, abort_priority, reset_priority, reply_priority;
    int state_at_abort, state_at_reset;

    void clear(void)
    {
        defer_next = finish_at_once = false;
        ticket = 0;
        parses = aborts = resets = replies = 0;
        parts = more_requests = 0;
        parse_priority = abort_priority = reset_priority = reply_priority = 99;
        state_at_abort = state_at_reset = -1;
    }
    void parse_command(Message *, Message **reply, Message **status)
    {
        parses++;
        parse_priority = uxTaskPriorityGet(NULL);
        *reply = parts ? &c_reply_part : &c_reply_now;
        *status = &c_status_ok;
        if (defer_next) {
            ticket = command_defer();
            if (finish_at_once) {
                command_deferred_done(ticket);
            }
        }
    }
    void deferred_reply(Message **reply, Message **status)
    {
        replies++;
        reply_priority = uxTaskPriorityGet(NULL);
        *reply = &c_reply_late;
        *status = &c_status_ok;
    }
    void get_more_data(Message **reply, Message **status)
    {
        c64_turn(false); // the C64 goes on while the next block is fetched
        *reply = (--parts > 0) ? &c_reply_mid[more_requests % 2] : &c_reply_end;
        more_requests++;
        *status = &c_status_ok;
    }
    bool is_quick(Message *command) { return command->message[1] == 0x01; }
    void abort(int) { aborts++; abort_priority = uxTaskPriorityGet(NULL); state_at_abort = gw.state; }
    void c64_reset(void) { resets++; reset_priority = uxTaskPriorityGet(NULL); state_at_reset = gw.state; }
};

static FakeTarget fake;
static const uint8_t c_cmd_fake[]          = { 0x07, 0x10 };
static const uint8_t c_cmd_fake_no_reply[] = { 0x87, 0x10 };

static void begin(const char *name)
{
    current = name;
    fake.clear();
    gw.accept_after = -1;
    gw.accept_counting = false;
    gw.c64_watch = NULL;
    gw.case_irq_entries = 0;
    // The C64 is idle, as after the abort that every test ends with.
    c64_abort();
    run_server();
    CHECK(gw.state == 0 && gw.handshake_in == 0 && gw.irq_mask == 0);
    fake.clear();
    gw.idle_validates = 0;
    gw.error_busy = false;
}

static void start_deferred(const uint8_t *command, int length)
{
    fake.defer_next = true;
    c64_push(command, length);
    run_server();
    fake.defer_next = false;
}

static void expect_next_command_works(void)
{
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    run_server();
    CHECK(!gw.error_busy);
    CHECK(response_is("NOW"));
}

// --- the cases ------------------------------------------------------------------------

static void test_reply_when_done(void)
{
    begin("deferred reply");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    CHECK(gw.state == 1);                  // BUSY, as while a target works
    CHECK(gw.handshake_in & 1);            // the command is not accepted yet
    CHECK(gw.irq_mask & CMD_NEW_COMMAND);  // and no second new-command interrupt
    CHECK(fake.replies == 0);
    command_deferred_done(fake.ticket);
    run_server();
    CHECK(fake.replies == 1);
    CHECK(response_is("LATE"));
    CHECK(gw.status_length == 5 && !memcmp(gw.memory + 0x800 + STAT_START, "00,OK", 5));
    CHECK(gw.handshake_in == 0 && gw.irq_mask == 0);
}

static void test_done_before_return(void)
{
    begin("done before parse_command returns");
    fake.finish_at_once = true;
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    CHECK(fake.replies == 1);
    CHECK(response_is("LATE"));
    CHECK(gw.irq_mask == 0);
}

static void test_abort_while_pending(void)
{
    begin("abort while pending");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    c64_abort();
    run_server();
    CHECK(fake.aborts == 1);
    CHECK(gw.state == 0 && gw.handshake_in == 0);
    CHECK(gw.irq_mask == 0);
    // The late result
    command_deferred_done(fake.ticket);
    run_server();
    CHECK(fake.replies == 0);
    CHECK(gw.state == 0 && gw.idle_validates == 0);
    expect_next_command_works();
}

static void test_abort_before_wake(void)
{
    begin("abort raised before the completion is seen");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    gw.hold_irq = true;
    c64_abort();                        // its interrupt has not run yet
    command_deferred_done(fake.ticket); // so the wake-up is first in the queue
    run_server();
    CHECK(fake.replies == 0);
    CHECK(gw.idle_validates == 0 && !(gw.state & 2));
    gw.hold_irq = false;
    gw_irq();
    run_server();
    CHECK(fake.aborts == 1 && fake.replies == 0);
    CHECK(gw.state == 0 && gw.irq_mask == 0);
    expect_next_command_works();
}

static void test_reset_while_pending(void)
{
    begin("reset while pending");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    c64_reset();
    run_server();
    CHECK(fake.resets == 1);
    CHECK(gw.state == 0 && gw.handshake_in == 0 && gw.irq_mask == 0);
    command_deferred_done(fake.ticket);
    run_server();
    CHECK(fake.replies == 0);
    CHECK(gw.state == 0 && gw.idle_validates == 0);
    expect_next_command_works();
}

static void test_reset_item_dropped(void)
{
    begin("reset while pending, its queue item dropped");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    fill_queue(0x08); // no flag the server acts on
    c64_reset();      // the ISR cannot post its abort
    run_server();
    CHECK(fake.resets == 1);
    CHECK(gw.state == 0 && gw.irq_mask == 0);
    expect_next_command_works();
}

static void test_late_result_after_abort(void)
{
    begin("late result after abort, next command idle");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    uint32_t old_ticket = fake.ticket;
    c64_abort();
    run_server();
    // The C64 reads state 00 and moves on; the old result must not appear as a reply.
    command_deferred_done(old_ticket);
    run_server();
    CHECK(gw.state == 0);
    CHECK(gw.idle_validates == 0);
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    CHECK(!gw.error_busy);
    run_server();
    CHECK(response_is("NOW"));
}

static void test_ticket_mismatch(void)
{
    begin("ticket mismatch");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    uint32_t first = fake.ticket;
    c64_abort();
    run_server();
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    uint32_t second = fake.ticket;
    CHECK(second != first);
    command_deferred_done(first); // the cancelled job finishes while the second one waits
    run_server();
    CHECK(fake.replies == 0);
    CHECK(gw.state == 1);
    command_deferred_done(second);
    run_server();
    CHECK(fake.replies == 1);
    CHECK(response_is("LATE"));
}

static void test_full_queue(void)
{
    begin("full wake queue");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    fill_queue(0x08);
    UBaseType_t before = uxQueueMessagesWaiting(cmd_if.queue);
    command_deferred_done(fake.ticket); // its wake-up does not fit
    CHECK(uxQueueMessagesWaiting(cmd_if.queue) == before);
    run_server();
    CHECK(fake.replies == 1);
    CHECK(response_is("LATE"));
}

static void test_no_reply(void)
{
    begin("NO_REPLY stays BUSY until done");
    start_deferred(c_cmd_fake_no_reply, sizeof(c_cmd_fake_no_reply));
    CHECK(gw.state == 1);
    command_deferred_done(fake.ticket);
    run_server();
    CHECK(fake.replies == 1);
    CHECK(gw.state == 0 && gw.handshake_in == 0 && gw.irq_mask == 0);
    CHECK(gw.idle_validates == 0);
    expect_next_command_works();
}

// The server answers the C64 above the network services; a target's own work, which can
// be long, runs at the level the services share, so it cannot starve them.
static void test_priorities(void)
{
    begin("priority ladder");
    CHECK(uxTaskPriorityGet(NULL) == PRIO_C64_SERVICE);
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    CHECK(fake.parse_priority == PRIO_HW_SERVICE);
    CHECK(uxTaskPriorityGet(NULL) == PRIO_C64_SERVICE);
    command_deferred_done(fake.ticket);
    run_server();
    CHECK(fake.reply_priority == PRIO_HW_SERVICE);
    CHECK(uxTaskPriorityGet(NULL) == PRIO_C64_SERVICE);
    c64_abort(); // the C64 is done with that reply
    run_server();
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    c64_reset();
    run_server();
    // The C64 is released first, at the server's level; the targets clean up at theirs.
    CHECK(fake.reset_priority == PRIO_HW_SERVICE && fake.state_at_reset == 0);
    CHECK(fake.abort_priority == PRIO_HW_SERVICE && fake.state_at_abort == 0);
    CHECK(uxTaskPriorityGet(NULL) == PRIO_C64_SERVICE);
    CHECK(PRIO_HW_SERVICE < PRIO_C64_SERVICE && PRIO_NETSERVICE < PRIO_C64_SERVICE);
    // A quick command (here IDENTIFY) runs at the server's own level.
    expect_next_command_works();
    c64_abort();
    run_server();
    const uint8_t identify[] = { 0x07, 0x01 };
    c64_push(identify, sizeof(identify));
    run_server();
    CHECK(fake.parse_priority == PRIO_C64_SERVICE);
    CHECK(response_is("NOW"));
    c64_abort();
    run_server();
    expect_next_command_works();
}

// On the device the server, being higher, runs as soon as the worker posts its wake-up,
// before the worker goes on. It must find the ticket already written.
static void run_server_on_post(QueueHandle_t)
{
    host_rtos_send_hook() = NULL;
    run_server();
}

static void test_wake_preempts(void)
{
    begin("the server runs at the post of the wake-up");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    host_rtos_send_hook() = run_server_on_post;
    command_deferred_done(fake.ticket);
    host_rtos_send_hook() = NULL;
    CHECK(fake.replies == 1);
    CHECK(response_is("LATE"));
}

// A late report of an older ticket must not hide a newer one that is not seen yet: a
// second deferring target, or a worker preempted between its done and its report.
static void test_older_report_after_newer(void)
{
    begin("an older ticket reported after a newer one");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    uint32_t first = fake.ticket;
    c64_abort();
    run_server();
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    uint32_t second = fake.ticket;
    fill_queue(0x08);                  // the server has not run since
    command_deferred_done(second);
    command_deferred_done(first);      // the preempted worker of the aborted command
    run_server();
    CHECK(fake.replies == 1);
    CHECK(response_is("LATE"));
}

// Where the gateware is reset with the C64 (U2: sys_reset), the command it held is gone
// before the reset interrupt has run. A completion seen in between must not be sent: the
// interface reads idle, not BUSY.
static void test_gateware_reset_first(void)
{
    begin("gateware reset before its interrupt");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    gw.state = 0;
    gw.handshake_in = 0;
    gw.command_length = 0;
    gw.hold_irq = true;
    command_deferred_done(fake.ticket);
    run_server();
    CHECK(fake.replies == 0);
    CHECK(gw.state == 0 && gw.idle_validates == 0);
    gw.hold_irq = false;
    c64_reset();
    run_server();
    CHECK(gw.state == 0 && gw.irq_mask == 0);
    expect_next_command_works();
}

// The reset interrupt ends what COPY_UI_PATH may report; a capture made after it is good.
static void test_launch_path_reset(void)
{
    current = "launch-path";
    char buf[LAUNCH_PATH_MAX];
    launch_path_set("/Usb0/games");
    CHECK(launch_path_get(buf, sizeof(buf)) && !strcmp(buf, "/Usb0/games"));
    c64_reset();
    CHECK(!launch_path_get(buf, sizeof(buf)));
    launch_path_set("/Usb0/games");
    CHECK(launch_path_get(buf, sizeof(buf)));
}

// The queue is full when a C64 flag raises the interrupt, so its post is dropped.
static void test_full_queue_in_irq(void)
{
    begin("full queue in the interrupt handler");
    fill_queue(0x08);
    irq_console_writes = 0;
    uint32_t overflows = cmd_if.queue_overflows;
    c64_abort();
    CHECK(irq_console_writes == 0);
    CHECK(cmd_if.queue_overflows == overflows + 1);
    run_server();
    expect_next_command_works();
}

// A dropped post leaves its flag masked. The server must unmask it once it has caught up,
// or the C64 is never heard on that flag again.
static void test_new_command_dropped(void)
{
    begin("new command dropped from a full queue");
    fill_queue(0x08);
    gw.irq_entries = 0;
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    CHECK(gw.irq_entries == 1);            // no spin while the queue stays full
    CHECK(fake.parses == 0);
    run_server();
    CHECK(gw.irq_entries == 2);            // raised once more, and posted
    CHECK(fake.parses == 1);
    CHECK(response_is("NOW"));
    CHECK(gw.handshake_in == 0 && gw.irq_mask == 0);
}

static void test_abort_dropped(void)
{
    begin("abort dropped from a full queue");
    start_deferred(c_cmd_fake, sizeof(c_cmd_fake));
    fill_queue(0x08);
    gw.irq_entries = 0;
    c64_abort();
    CHECK(gw.irq_entries == 1);
    run_server();
    CHECK(gw.irq_entries == 2);
    CHECK(fake.aborts == 1);
    CHECK(gw.state == 0 && gw.handshake_in == 0 && gw.irq_mask == 0);
    expect_next_command_works();
}

// The queue fills with C64 resets while the server does not run, then a command is lost.
static void test_resets_fill_queue(void)
{
    begin("queue full of resets, then a new command");
    for (int i = 0; i < 16; i++) {
        c64_reset();
    }
    gw.irq_entries = 0;
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    CHECK(gw.irq_entries == 1);
    run_server();                          // the resets end that command
    CHECK(gw.state == 0 && gw.handshake_in == 0 && gw.irq_mask == 0);
    expect_next_command_works();
}

// The flag is raised again only behind everything queued before it: a reset in the queue
// ends the command, and must not leave an item for it that is then read as a null command.
static void test_dropped_behind_reset(void)
{
    begin("dropped command behind a queued reset");
    uint8_t item = 0x08;
    for (int i = 0; i < 15; i++) {
        xQueueSend(cmd_if.queue, &item, 0);
    }
    c64_reset();
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    run_server();
    CHECK(fake.parses == 0);
    CHECK(gw.state == 0 && gw.handshake_in == 0 && gw.irq_mask == 0);
    expect_next_command_works();
}

// Both flags of one overflow are raised again, not only the last one dropped.
static void test_two_flags_dropped(void)
{
    begin("two flags dropped from a full queue");
    fill_queue(0x08);
    gw.irq_entries = 0;
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    c64_abort();
    CHECK(gw.irq_entries == 2);
    CHECK(gw.irq_mask == (CMD_NEW_COMMAND | CMD_ABORT_DATA));
    run_server();
    CHECK(fake.aborts == 1);
    CHECK(gw.handshake_in == 0 && gw.irq_mask == 0);
    c64_abort();
    run_server();
    expect_next_command_works();
}

// The C64 aborts just after the server has found its queue empty. The abort's flag was
// dropped earlier and has been unmasked since, by the abort of a reset.
static bool abort_injected;

static void abort_at_empty_queue(QueueHandle_t, int waiting)
{
    if (waiting == 0) {
        host_rtos_waiting_hook() = NULL;
        abort_injected = true;
        c64_abort();
    }
}

static void serve_one(void)
{
    uint8_t item;
    if (xQueueReceive(cmd_if.queue, &item, 0) == pdTRUE) {
        cmd_if.handle_event(item);
    }
}

static void test_abort_at_unmask(void)
{
    begin("abort while a dropped abort is unmasked");
    uint8_t item = 0x08;
    for (int i = 0; i < 15; i++) {
        xQueueSend(cmd_if.queue, &item, 0);
    }
    c64_reset();  // its abort takes the last place
    c64_abort();  // dropped
    abort_injected = false;
    host_rtos_waiting_hook() = abort_at_empty_queue;
    for (int i = 0; i < 16 && !abort_injected; i++) {
        serve_one();
    }
    host_rtos_waiting_hook() = NULL;
    CHECK(abort_injected);
    CHECK(uxQueueMessagesWaiting(cmd_if.queue) == 1); // the abort is posted once
    // The C64 sends its next command as soon as the abort is answered. A second abort
    // item would wipe it, and it would be read as a null command.
    serve_one();
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    run_server();
    CHECK(response_is("NOW"));
}

// A reply of three blocks, up to the point where the C64 has been given the first one.
static void start_three_blocks(void)
{
    fake.parts = 2;
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    run_server();
    CHECK(response_is("PART") && gw.state == 3);
}

static void test_next_blocks(void)
{
    begin("three blocks, each accepted after the server is done");
    start_three_blocks();
    c64_accept();
    run_server();
    CHECK(fake.more_requests == 1); // one block for one accept
    CHECK(response_is("MID1") && gw.state == 3);
    CHECK(gw.handshake_in == 0 && gw.irq_mask == 0);
    c64_accept();
    run_server();
    CHECK(fake.more_requests == 2);
    CHECK(response_is("END") && gw.state == 2);
    c64_accept();
    run_server();
    CHECK(fake.more_requests == 2 && gw.state == 0);
}

// The server can be preempted after any register access, and the C64 can read a block and
// accept it as soon as it is validated. Every such point is tried; none may lose the accept.
static void test_accept_at_validate(void)
{
    bool reached = true;
    int delay;
    for (delay = 0; reached && delay < 50; delay++) {
        begin("next block accepted while the server is still at it");
        start_three_blocks();
        c64_accept();
        gw.accept_after = delay; // counted from the validation of the second block
        run_server();
        reached = (gw.accept_after < 0);
        if (!reached) { // the server finished first
            gw.accept_after = -1;
            c64_accept();
            run_server();
        }
        CHECK(fake.more_requests == 2);
        CHECK(response_is("END"));
        CHECK(gw.state == 2); // not left BUSY with no accept pending
        CHECK(gw.handshake_in == 0 && gw.irq_mask == 0);
        c64_accept();
        run_server();
        CHECK(gw.state == 0);
        expect_next_command_works();
    }
    CHECK(!reached && delay >= 2);
}

// $DF1C bit 1 tells the C64 that its accept is still being handled.
static const char *watch_next;
static int watch_early;

static void watch_accept_bit(void)
{
    if (!(gw.handshake_in & 2) && !response_is(watch_next)) {
        watch_early++;
    }
}

static void test_accept_bit_until_valid(void)
{
    static const char *const next[] = { "MID1", "END" };
    begin("accept bit stays set until the next block is valid");
    start_three_blocks();
    for (int i = 0; i < 2; i++) {
        c64_accept();
        CHECK(gw.handshake_in & 2);
        watch_next = next[i];
        watch_early = 0;
        gw.c64_watch = watch_accept_bit;
        run_server();
        gw.c64_watch = NULL;
        CHECK(watch_early == 0);
        CHECK(!(gw.handshake_in & 2) && response_is(next[i]));
    }
}

// The read loop of ultimateii-dos-lib: while (uii_isdataavailable()) { read; uii_accept(); }
// uii_accept() writes $02 and then waits for bit 1 to clear.
static struct {
    bool accepting, done;
    int blocks;
    char received[32];
} client;

static void client_step(void)
{
    while (!client.done) {
        if (client.accepting) {
            if (gw.handshake_in & 2) {
                return; // still in uii_accept()
            }
            client.accepting = false;
        }
        // uii_isdataavailable(): $DF1C bit 7
        if (!((gw.state & 2) && !(gw.handshake_in & 4) && gw.response_read < gw.response_length)) {
            client.done = true;
            break;
        }
        strncat(client.received, (char *)gw.memory + 0x800 + RESP_START, gw.response_length);
        gw.response_read = gw.response_length;
        client.blocks++;
        client.accepting = true;
        c64_accept();
    }
}

static void test_client_waits_for_accept_bit(void)
{
    begin("client that waits for the accept bit, then asks for data");
    fake.parts = 3;
    c64_push(c_cmd_fake, sizeof(c_cmd_fake));
    run_server();
    memset(&client, 0, sizeof(client));
    gw.c64_watch = client_step;
    gw.c64_acting = true;
    client_step();
    gw.c64_acting = false;
    for (int i = 0; i < 8; i++) {
        run_server();
    }
    gw.c64_watch = NULL;
    CHECK(client.done);
    CHECK(client.blocks == 4);
    CHECK(!strcmp(client.received, "PARTMID1MID2END"));
    CHECK(gw.state == 0);
}

int main(int argc, char **argv)
{
    const char *only = (argc > 1) ? argv[1] : NULL;
    command_targets[7] = &fake;
    host_rtos_critical_exit_hook() = gw_irq;
    CMD_IF_IRQMASK_CLEAR = 7; // as run_task does
    vTaskPrioritySet(NULL, PRIO_C64_SERVICE); // as the task is created

    struct { const char *name; void (*run)(void); } cases[] = {
        { "reply",        test_reply_when_done },
        { "early",        test_done_before_return },
        { "abort",        test_abort_while_pending },
        { "abort-first",  test_abort_before_wake },
        { "reset",        test_reset_while_pending },
        { "reset-drop",   test_reset_item_dropped },
        { "late",         test_late_result_after_abort },
        { "ticket",       test_ticket_mismatch },
        { "full-queue",   test_full_queue },
        { "no-reply",     test_no_reply },
        { "priority",     test_priorities },
        { "preempt",      test_wake_preempts },
        { "older",        test_older_report_after_newer },
        { "gw-reset",     test_gateware_reset_first },
        { "launch-path",  test_launch_path_reset },
        { "irq-full",     test_full_queue_in_irq },
        { "drop-new",     test_new_command_dropped },
        { "drop-abort",   test_abort_dropped },
        { "drop-resets",  test_resets_fill_queue },
        { "drop-order",   test_dropped_behind_reset },
        { "drop-two",     test_two_flags_dropped },
        { "drop-race",    test_abort_at_unmask },
        { "next-blocks",  test_next_blocks },
        { "accept-race",  test_accept_at_validate },
        { "accept-bit",   test_accept_bit_until_valid },
        { "accept-wait",  test_client_waits_for_accept_bit },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (!only || !strcmp(only, cases[i].name)) {
            cases[i].run();
        }
    }
    printf("UCI deferral: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
