/*
 * A read of a running C64 (dma_load_raw_buffer on the U64 family) against a reply of the
 * UCI Server that the C64 has not accepted yet. Every byte that such a read takes from the
 * running machine costs the 6510 one cycle. On hardware a program that was reading a reply
 * lost bytes during such a read (measured); presumably the 6510's read of $DF1E or $DF1F is
 * repeated, and the command interface pops twice.
 *
 * The UCI Server is command_intf.cc, the read is cut out of c64_subsys.cc (see the
 * Makefile), and the gateware is a model of
 * fpga/io/command_interface/vhdl_source/command_protocol.vhd. The model assumes the worst
 * case: every stolen cycle falls on a read of the data register.
 *
 * The cases also hold the rest of the read: the pause after each byte, the ITU timer, the
 * periodic sleep, the ownership lock, and a machine that is frozen or already stopped.
 */
#include "command_intf.h"
#include "iomap.h"

#include <stdio.h>
#include <string.h>

extern "C" BaseType_t command_interface_irq(void);
extern "C" void ResetInterruptHandlerCmdIf(void) __attribute__((used));
extern "C" void outbyte(int c) { putchar(c); }

static int checks = 0;
static int failures = 0;
static const char *current = "";

#define CHECK_MSG(cond, text) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s: %s (line %d)\n", current, text, __LINE__); } } while (0)
#define CHECK(cond) CHECK_MSG(cond, #cond)

// --- the gateware -------------------------------------------------------------------

// Buffer layout of the model, in bytes from the start of the command interface RAM.
#define CMD_START  0x000
#define RESP_START 0x380
#define STAT_START 0x700

static struct Gateware {
    uint8_t memory[0x1000];     // registers, then the 2K RAM at 0x800
    int state;                  // slot_status(5 downto 4)
    uint8_t handshake_in;       // slot_status(2 downto 0)
    uint8_t irq_mask;
    int command_length, response_length, status_length, response_read, status_read;
    bool in_irq;
} gw;

uint8_t *uci_model_memory(void) { return gw.memory; }

static bool response_valid(void)
{
    return (gw.state & 2) && !(gw.handshake_in & 4) && (gw.response_read < gw.response_length);
}

static bool status_valid(void)
{
    return (gw.state & 2) && !(gw.handshake_in & 4) && (gw.status_read < gw.status_length);
}

static uint8_t slot_status(void)
{
    return (uint8_t)((response_valid() ? 0x80 : 0) | (status_valid() ? 0x40 : 0) |
                     (gw.state << 4) | gw.handshake_in);
}

static void gw_irq(void)
{
    if (!gw.in_irq && (gw.handshake_in & ~gw.irq_mask & 7)) {
        gw.in_irq = true;
        command_interface_irq();
        gw.in_irq = false;
    }
}

uint8_t uci_model_read(int reg)
{
    switch (reg) {
    case 0x2: return (uint8_t)(gw.state << 4);
    case 0x3: return slot_status();
    case 0x4: return CMD_START / 8;
    case 0x6: return RESP_START / 8;
    case 0x8: return STAT_START / 8;
    case 0xB: return gw.irq_mask;
    case 0xC: return (uint8_t)(RESP_START + gw.response_read);
    case 0xD: return (uint8_t)((RESP_START + gw.response_read) >> 8);
    case 0xE: return (uint8_t)gw.command_length;
    case 0xF: return (uint8_t)(gw.command_length >> 8);
    }
    return 0;
}

void uci_model_write(int reg, uint8_t value)
{
    switch (reg) {
    case 0x2: // c_cif_io_handshake_out
        if (value & 0x01) { gw.handshake_in &= ~1; gw.command_length = 0; }
        if (value & 0x02) { gw.handshake_in &= ~2; }
        if (value & 0x04) { gw.handshake_in &= ~4; }
        if (value & 0x10) {
            gw.state = 2 | ((value & 0x20) ? 1 : 0);
            gw.response_read = gw.status_read = 0;
        }
        if (value & 0x80) { gw.state = 0; gw.response_read = gw.status_read = 0; }
        break;
    case 0x4: gw.irq_mask |= value & 7; break;
    case 0x5: gw.irq_mask &= ~value & 7; break;
    case 0xA: gw.status_length = value; gw.status_read = 0; break;
    case 0xB: gw.irq_mask = value & 7; break;
    case 0xC: gw.response_length = (gw.response_length & 0x700) | value; gw.response_read = 0; break;
    case 0xD: gw.response_length = (gw.response_length & 0xFF) | ((value & 7) << 8); break;
    }
    gw_irq();
}

// --- the C64 program ------------------------------------------------------------------

static void c64_push(const uint8_t *command, int length)
{
    memcpy(gw.memory + 0x800 + CMD_START, command, length);
    gw.command_length = length;
    if (gw.state == 0) {
        gw.state = 1;
        gw.handshake_in |= 1;
    }
    gw_irq();
}

// LDA $DF1E and LDA $DF1F: the gateware pops on every read.
static uint8_t c64_read_data(void)
{
    uint8_t value = response_valid() ? gw.memory[0x800 + RESP_START + gw.response_read] : 0;
    gw.response_read++;
    return value;
}

static uint8_t c64_read_status(void)
{
    uint8_t value = status_valid() ? gw.memory[0x800 + STAT_START + gw.status_read] : 0;
    gw.status_read++;
    return value;
}

static void c64_accept(void) // data accept, bit 1 of the control register
{
    if (gw.state & 2) {
        gw.handshake_in |= (gw.state & 1) << 1;
        gw.state &= 1;
    }
    gw_irq();
}

static void c64_abort(void)
{
    gw.handshake_in |= 4;
    gw_irq();
}

// --- the target and the UCI Server task -------------------------------------------------

static uint8_t reply_data[64];
static uint8_t reply_status[16];
static Message c_data = { 0, true, reply_data };
static Message c_stat = { 0, true, reply_status };

class ReplyTarget : public CommandTarget
{
    void parse_command(Message *, Message **reply, Message **status)
    {
        *reply = &c_data;
        *status = &c_stat;
    }
};

static ReplyTarget reply_target;
static const uint8_t c_command[] = { 0x07, 0x10 };
static const char c_data_text[] = "THE REPLY THAT THE C64 PROGRAM READS";
static const char c_status_text[] = "00,OK";

static void set_reply(const char *data, const char *status, bool last)
{
    c_data.length = (int)strlen(data);
    c_data.last_part = last;
    memcpy(reply_data, data, c_data.length);
    c_stat.length = (int)strlen(status);
    memcpy(reply_status, status, c_stat.length);
}

static void run_server(void)
{
    uint8_t item;
    while (xQueueReceive(cmd_if.queue, &item, 0) == pdTRUE) {
        cmd_if.handle_event(item);
    }
}

static void post_reply(void)
{
    c64_push(c_command, sizeof(c_command));
    run_server();
}

// --- the machine that the read runs on ------------------------------------------------

#define WINDOW_SIZE 65536

static unsigned char window[WINDOW_SIZE];
static bool machine_stopped;
static int suspended;               // vTaskSuspendAll depth
static int stops, resumes;
static int live_bytes;              // bytes taken while the 6510 was running
static int stolen_with_reply;       // of those, while a reply was pending
static int post_after;              // post the reply once this many live bytes were taken; -1: never
static int waits, sleeps, reports;  // pauses between bytes, one-tick sleeps, printed fallbacks
static int badly_paced;             // live bytes not preceded by one pause per earlier byte
static int locks;                   // ownership lock depth
static int frozen_copies;
static uint8_t itu_timer;

// The UCI Server has a higher priority than the REST task: it runs as soon as it has work
// and the scheduler is not suspended.
static void preempt(void)
{
    if (!suspended && (post_after >= 0) && (live_bytes >= post_after)) {
        post_after = -1;
        post_reply();
    }
}

static void model_delay(TickType_t) { sleeps++; preempt(); }
static void model_printf(const char *) { reports++; }
static void vTaskSuspendAll(void) { preempt(); suspended++; }
static BaseType_t xTaskResumeAll(void) { suspended--; preempt(); return pdFALSE; }

// One byte of the memory window, or of the caller's buffer.
struct WindowByte
{
    unsigned char value;
    WindowByte() : value(0) { }
    WindowByte(unsigned char v) : value(v) { }
    operator unsigned char() const { return value; }
    WindowByte &operator=(const volatile WindowByte &from)
    {
        const unsigned char *p = (const unsigned char *)&from.value;
        if (p >= window && p < window + WINDOW_SIZE) {
            preempt();
            if (!machine_stopped) {
                if (waits != live_bytes) {
                    badly_paced++;
                }
                live_bytes++;
                if (gw.state & 2) {
                    stolen_with_reply++;
                    if (response_valid()) {
                        c64_read_data();
                    } else if (status_valid()) {
                        c64_read_status();
                    }
                }
            }
        }
        value = from.value;
        return *this;
    }
};

// The stop-and-copy path copies with memcpy; it must have stopped the machine first.
static void *memcpy(WindowByte *to, const void *from, size_t length)
{
    const WindowByte *p = (const WindowByte *)from;
    for (size_t i = 0; i < length; i++) {
        to[i] = p[i];
    }
    return to;
}

class C64
{
public:
    static const TickType_t OWNERSHIP_WAIT = 2000;
    struct HostClient { bool release_host(void) { return true; } };
    HostClient *client;
    bool isFrozen;
    bool lock_ownership(TickType_t) { locks++; return true; }
    void unlock_ownership(void) { locks--; }
    void release_ownership(void) { }
    bool is_stopped(void) { return machine_stopped; }
    // The program ran on until here: the memory is no longer what a live pass saw.
    void stop(bool)
    {
        machine_stopped = true;
        stops++;
        for (int i = 0; i < WINDOW_SIZE; i++) {
            window[i] ^= 0x5A;
        }
    }
    void resume(void) { machine_stopped = false; resumes++; }
    void dma_transfer_frozen(uint16_t offset, void *buffer, int length, int)
    {
        frozen_copies++;
        unsigned char *to = (unsigned char *)buffer;
        for (int i = 0; i < length; i++) {
            to[i] = window[offset + i];
        }
    }
};

#define C64_MEMORY_BASE ((uintptr_t)window)
#define ITU_TIMER 3
static uint8_t ioRead8(int) { return itu_timer; }
static void wait_10us(int count)
{
    // Two counts, with the scheduler suspended: the timer is shared.
    if (count == 2 && suspended) {
        waits++;
    }
    itu_timer = 0;
}
#define vTaskDelay model_delay
#define printf model_printf

static void ioWrite8(int, const WindowByte &value) { itu_timer = value; }

#define uint8_t WindowByte
class C64_Subsys
{
public:
    C64 *c64;
    int dma_load_raw_buffer(uint16_t offset, uint8_t *buffer, int length, int rw, bool stop_cpu = false);
};
#include "dma_load_raw_buffer.inc"
#undef uint8_t
#undef vTaskDelay
#undef printf

static C64 machine;
static C64_Subsys subsys;
static WindowByte result[WINDOW_SIZE];

// --- the cases ------------------------------------------------------------------------

static void begin(const char *name)
{
    current = name;
    post_after = -1;
    c64_abort();
    run_server();
    CHECK(gw.state == 0 && gw.handshake_in == 0);
    set_reply(c_data_text, c_status_text, true);
    machine_stopped = false;
    stops = resumes = live_bytes = stolen_with_reply = 0;
    waits = sleeps = reports = badly_paced = locks = frozen_copies = 0;
    machine.isFrozen = false;
    itu_timer = 0x37;
}

// The read itself, and what has to hold after any of them.
static void call_read(int length, bool stop_cpu)
{
    memset((void *)result, 0, sizeof(result));
    CHECK(subsys.dma_load_raw_buffer(0x0400, result, length, 1, stop_cpu) == length);
    CHECK_MSG(!memcmp(result, window + 0x0400, length), "the data is not one copy of the memory");
    CHECK(stops == resumes);
    CHECK(suspended == 0);
    CHECK_MSG(locks == 0, "the ownership lock is still held");
    CHECK_MSG(itu_timer == 0x37, "the ITU timer was not put back");
    CHECK_MSG(badly_paced == 0, "bytes were taken without a pause between them");
}

// A default (live) read of a machine that runs.
static void read_memory(int length)
{
    call_read(length, false);
    CHECK(!machine_stopped);
    // A pause after every live byte but the last of the range, a sleep every 2048, and a
    // line on the console when the read had to stop the machine.
    int paused = (stops == 0) ? length - 1 : live_bytes;
    CHECK(waits == paused);
    CHECK(sleeps == paused / 2048);
    CHECK(reports == (stops ? 1 : 0));
    CHECK_MSG(stolen_with_reply == 0,
              "a byte of the running C64 was read through the window (a stolen cycle) "
              "while the command interface had a reply pending");
}

// What is left of the reply arrives complete.
static void expect_reply(const char *data, const char *status)
{
    char got[64];
    int i = 0;
    while ((slot_status() & 0x80) && i < 63) {
        got[i++] = (char)c64_read_data();
    }
    got[i] = 0;
    CHECK_MSG(!strcmp(got, data), "the C64 program lost bytes of the reply data");
    i = 0;
    while ((slot_status() & 0x40) && i < 63) {
        got[i++] = (char)c64_read_status();
    }
    got[i] = 0;
    CHECK_MSG(!strcmp(got, status), "the C64 program lost bytes of the status");
}

static void test_stopped_and_frozen(void)
{
    begin("machine already stopped");
    machine_stopped = true;
    call_read(256, false);
    CHECK(machine_stopped && stops == 0);
    CHECK(waits == 0 && live_bytes == 0);

    begin("machine frozen");
    machine.isFrozen = true; // and not reported as stopped: the freeze alone decides
    call_read(256, false);
    CHECK(frozen_copies == 1);
    CHECK(waits == 0 && live_bytes == 0);

    begin("mode=stop");
    call_read(256, true);
    CHECK(stops == 1 && waits == 0 && live_bytes == 0 && reports == 0);
}

static void test_no_reply_is_live(void)
{
    begin("no reply pending");
    read_memory(8192);
    CHECK(stops == 0 && live_bytes == 8192 && sleeps == 3);
    begin("no reply pending, 4 KB");
    read_memory(4096);
    CHECK(stops == 0);
    CHECK(live_bytes == 4096);
}

static void test_command_busy_is_live(void)
{
    begin("command not answered yet");
    c64_push(c_command, sizeof(c_command)); // the server has not run
    read_memory(256);
    CHECK(stops == 0);
    CHECK(live_bytes == 256);
}

// The last byte may just have been popped: until the C64 accepts, it may still be reading.
static void test_reply_read_but_not_accepted(void)
{
    begin("reply read to the end, not accepted");
    post_reply();
    expect_reply(c_data_text, c_status_text);
    read_memory(256);
    CHECK(stops == 1);
    CHECK(live_bytes == 0);
}

static void test_reply_accepted_is_live(void)
{
    begin("reply accepted without being read");
    post_reply();
    c64_accept();
    read_memory(256);
    CHECK(stops == 0);
    CHECK(live_bytes == 256);
}

static void test_reply_before_the_read(void)
{
    begin("reply pending before the read");
    post_reply();
    read_memory(4096);
    CHECK(stops == 1);
    CHECK(live_bytes == 0);
    expect_reply(c_data_text, c_status_text);
}

static void test_status_only(void)
{
    begin("status-only reply");
    set_reply("", c_status_text, true);
    post_reply();
    read_memory(256);
    CHECK(stops == 1);
    expect_reply("", c_status_text);
}

static void test_status_left(void)
{
    begin("data read, status not yet");
    post_reply();
    while (slot_status() & 0x80) {
        c64_read_data();
    }
    read_memory(256);
    CHECK(stops == 1);
    expect_reply("", c_status_text);
}

static void test_more_data(void)
{
    begin("reply with more data to come");
    set_reply(c_data_text, c_status_text, false);
    post_reply();
    CHECK(gw.state == 3);
    read_memory(256);
    CHECK(stops == 1);
    expect_reply(c_data_text, c_status_text);
}

static void reply_during_read(const char *name, const char *data, int length, int after)
{
    begin(name);
    set_reply(data, c_status_text, true);
    post_after = after;
    read_memory(length);
    CHECK(post_after == -1); // the reply was posted while the read ran
    CHECK(stops == 1);
    CHECK(live_bytes == after);
    expect_reply(data, c_status_text);
}

int main()
{
    for (int i = 0; i < WINDOW_SIZE; i++) {
        window[i] = (unsigned char)(i * 7 + (i >> 8));
    }
    command_targets[7] = &reply_target;
    subsys.c64 = &machine;

    test_stopped_and_frozen();
    test_no_reply_is_live();
    test_command_busy_is_live();
    test_reply_accepted_is_live();
    test_reply_before_the_read();
    test_reply_read_but_not_accepted();
    test_status_only();
    test_status_left();
    test_more_data();
    reply_during_read("reply posted before the first byte", c_data_text, 4096, 0);
    reply_during_read("reply posted after the first byte", c_data_text, 4096, 1);
    reply_during_read("reply posted in the middle of a read", c_data_text, 4096, 1000);
    reply_during_read("reply posted before the last byte", c_data_text, 4096, 4095);
    reply_during_read("reply posted over the periodic sleep", c_data_text, 8192, 2048);
    reply_during_read("status-only reply posted during a read", "", 4096, 100);

    printf("uci live read: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
