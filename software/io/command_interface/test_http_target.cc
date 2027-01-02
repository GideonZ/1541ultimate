#include "http_target.h"
#include "dump_hex.h"
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <signal.h>
#include <time.h>
#include <pthread.h>
#include <poll.h>
#include <netdb.h>
#include <sys/stat.h>

// these globals will be filled in by the clients
CommandTarget *command_targets[CMD_IF_MAX_TARGET+1];

Message c_message_no_target      = {  9, true, (uint8_t *)"NO TARGET" };
Message c_status_ok              = {  5, true, (uint8_t *)"00,OK" };
Message c_status_unknown_command = { 18, true, (uint8_t *)"21,UNKNOWN COMMAND" };
Message c_message_empty          = {  0, true, (uint8_t *)"" };

// The UCI Server's side of command_defer: it waits for the worker as the server task
// does, and records every ticket that the worker reports done.
static pthread_mutex_t deferral_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t deferral_changed = PTHREAD_COND_INITIALIZER;
static bool deferral_requested = false;
static uint32_t deferral_ticket = 0;
static bool deferral_reported[4096];

uint32_t command_defer(void)
{
    deferral_requested = true;
    return ++deferral_ticket;
}

void command_deferred_done(uint32_t ticket)
{
    pthread_mutex_lock(&deferral_lock);
    deferral_reported[ticket % 4096] = true;
    pthread_cond_broadcast(&deferral_changed);
    pthread_mutex_unlock(&deferral_lock);
}

static bool deferral_done(uint32_t ticket, int timeout_ms)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += timeout_ms / 1000;
    deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&deferral_lock);
    while (!deferral_reported[ticket % 4096] &&
           pthread_cond_timedwait(&deferral_changed, &deferral_lock, &deadline) == 0) {
    }
    bool done = deferral_reported[ticket % 4096];
    pthread_mutex_unlock(&deferral_lock);
    return done;
}

static Message c_cmd_identify      = {  2, true, (uint8_t *)"\x06\x01" };
static Message c_cmd_header_create = { 46, true, (uint8_t *)"\x06\x11\x01""hackerswithstyle.se/leet/search/aql/presets" };
static Message c_cmd_header_add1   = { 28, true, (uint8_t *)"\x06\x13\x00""Accept-encoding: identity" };
static Message c_cmd_header_add2   = { 29, true, (uint8_t *)"\x06\x13\x00""User-Agent: Assembly Query" };
static Message c_cmd_header_add3   = { 22, true, (uint8_t *)"\x06\x13\x00""Client-Id: Ultimate" };
static Message c_cmd_header_add4   = { 20, true, (uint8_t *)"\x06\x13\x00""Connection: close" };
static Message c_cmd_header_query  = { 15, true, (uint8_t *)"\x06\x14\x00""Client-Id" };
static Message c_cmd_header_list1  = {  4, true, (uint8_t *)"\x06\x15\x00\x00" };
static Message c_cmd_header_list2  = {  4, true, (uint8_t *)"\x06\x15\x00\x01" };
static Message c_cmd_header_list3  = {  4, true, (uint8_t *)"\x06\x15\x01\x00" };
static Message c_cmd_header_free   = {  3, true, (uint8_t *)"\x06\x12\x00" };

static Message c_cmd_body_create   = {  3, true, (uint8_t *)"\x06\x21\x02" };
static Message c_cmd_body_add_int  = { 11, true, (uint8_t *)"\x06\x23\x00\x05""width""\xF4\x01" };
static Message c_cmd_body_add_bool = { 12, true, (uint8_t *)"\x06\x24\x00\x07""visible""\x01" };
static Message c_cmd_body_add_str  = { 24, true, (uint8_t *)"\x06\x25\x00\x05""title""\x0e""Commodore Intl" };
static Message c_cmd_body_add_obj  = {  8, true, (uint8_t *)"\x06\x26\x00\x04""user" };
static Message c_cmd_body_add_array= {  8, true, (uint8_t *)"\x06\x27\x00\x04""cars" };
static Message c_cmd_body_add_car1 = {  9, true, (uint8_t *)"\x06\x25\x00\x00\x04""Opel" };
static Message c_cmd_body_add_car2 = { 12, true, (uint8_t *)"\x06\x25\x00\x00\x07""Renault" };
static Message c_cmd_body_add_car3 = { 11, true, (uint8_t *)"\x06\x25\x00\x00\x06""Toyota" };
static Message c_cmd_body_add_car4 = { 15, true, (uint8_t *)"\x06\x25\x00\x00\x0a""Mitsubishi" };
static Message c_cmd_body_add_car5 = { 13, true, (uint8_t *)"\x06\x25\x00\x00\x08""Mercedes" };
static Message c_cmd_body_up       = {  3, true, (uint8_t *)"\x06\x28\x00" };
static Message c_cmd_body_add_bool2= { 10, true, (uint8_t *)"\x06\x24\x00\x05""close""\x01" };
static Message c_cmd_body_query1   = { 14, true, (uint8_t *)"\x06\x2A\x00""user/cars%2" };
static Message c_cmd_body_queryall1= {  3, true, (uint8_t *)"\x06\x2A\x00" };

static Message c_cmd_body_create2  = {  3, true, (uint8_t *)"\x06\x21\x03" };
static Message c_cmd_body2_add_1   = {  4, true, (uint8_t *)"\x06\x26\x01\x00" };
static Message c_cmd_body2_add_2   = { 14, true, (uint8_t *)"\x06\x25\x01\x04""user""\x05""1541u" };
static Message c_cmd_body2_add_3   = { 15, true, (uint8_t *)"\x06\x25\x01\x04""name""\x06""Gideon" };
static Message c_cmd_body2_up_1    = {  3, true, (uint8_t *)"\x06\x28\x01" };
static Message c_cmd_body2_add_4   = {  4, true, (uint8_t *)"\x06\x26\x01\x00" };
static Message c_cmd_body2_add_5   = { 16, true, (uint8_t *)"\x06\x25\x01\x04""user""\x07""bvl1999" };
static Message c_cmd_body2_add_6   = { 13, true, (uint8_t *)"\x06\x25\x01\x04""name""\x04""Bart" };
static Message c_cmd_body2_up_2    = {  3, true, (uint8_t *)"\x06\x28\x01" };
static Message c_cmd_body2_query1  = { 10, true, (uint8_t *)"\x06\x2A\x01""%1/name" };
static Message c_cmd_body2_add_7   = {  4, true, (uint8_t *)"\x06\x27\x01\x00" };
static Message c_cmd_body2_add_8   = {  5, true, (uint8_t *)"\x06\x23\x01\x00\xEB" };
static Message c_cmd_body2_add_9   = {  5, true, (uint8_t *)"\x06\x23\x01\x00\xEC" };
static Message c_cmd_body2_add_10  = {  5, true, (uint8_t *)"\x06\x23\x01\x00\xED" };
static Message c_cmd_body2_query2  = {  8, true, (uint8_t *)"\x06\x2A\x01""%2/%1" };
static Message c_cmd_body2_queryall= {  3, true, (uint8_t *)"\x06\x2A\x01" };

static Message c_cmd_body_free_00  = {  3, true, (uint8_t *)"\x06\x22\x00" };
static Message c_cmd_body_free_01  = {  3, true, (uint8_t *)"\x06\x22\x01" };
static Message c_exchange          = {  4, true, (uint8_t *)"\x06\x31\x00\xFF" };
static Message c_exchange_raw      = {  4, true, (uint8_t *)"\x06\x32\x00\xFF" };

static Message c_cmd_free_all      = {  2, true, (uint8_t *)"\x06\x10" };

static const char status_ok[]      = "000 OK";
static const char status_bad_cmd[] = "400 BAD COMMAND";
static const char status_bad_req[] = "400 BAD REQUEST";
static const char status_no_more[] = "500 NO MORE DATA";

static int checks = 0;
static int failures = 0;
static int saved_stdout = -1;

// Sockets closed by the UCI Server's thread (the test's main thread) while it runs the
// target. The worker owns its socket and closes it before it hands the job back; a close
// here would be a socket touched by two tasks. close() is wrapped at link time.
extern "C" int __real_close(int fd);
static pthread_t uci_thread = pthread_self();
static volatile bool in_target = false;
static int uci_socket_closes = 0;

extern "C" int __wrap_close(int fd)
{
    struct stat st;
    if (in_target && pthread_equal(pthread_self(), uci_thread) && fstat(fd, &st) == 0 && S_ISSOCK(st.st_mode)) {
        uci_socket_closes++;
    }
    return __real_close(fd);
}

// A name lookup that waits while the test holds it, for "held.dns"; others resolve as usual.
extern "C" int __real_gethostbyname_r(const char *, struct hostent *, char *, size_t, struct hostent **, int *);
static pthread_mutex_t dns_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t dns_changed = PTHREAD_COND_INITIALIZER;
static bool dns_held = false;
static bool dns_waiting = false;

extern "C" int __wrap_gethostbyname_r(const char *name, struct hostent *ret, char *buf, size_t len,
                                      struct hostent **result, int *err)
{
    if (!strcmp(name, "held.dns")) {
        pthread_mutex_lock(&dns_lock);
        dns_waiting = true;
        pthread_cond_broadcast(&dns_changed);
        while (dns_held) {
            pthread_cond_wait(&dns_changed, &dns_lock);
        }
        dns_waiting = false;
        pthread_mutex_unlock(&dns_lock);
        name = "127.0.0.1";
    }
    return __real_gethostbyname_r(name, ret, buf, len, result, err);
}

// lwIP's TCP send buffer is 16 KB; the host's grows to megabytes and would take a whole
// request at once. While set, a new TCP socket gets a small one, as on the device.
extern "C" int __real_socket(int, int, int);
static volatile bool small_send_buffer = false;

extern "C" int __wrap_socket(int domain, int type, int protocol)
{
    int fd = __real_socket(domain, type, protocol);
    if (fd >= 0 && small_send_buffer && (type & 0xF) == SOCK_STREAM) {
        int size = 4096;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
    }
    return fd;
}

// lwIP checks a send timeout only when the write is entered again, so a send slice of
// 100 ms really lasts about a second. While set, the socket timeouts of a new
// connection are made that coarse.
extern "C" int __real_setsockopt(int, int, int, const void *, socklen_t);
static volatile int coarse_slice_ms = 0;

extern "C" int __wrap_setsockopt(int fd, int level, int name, const void *value, socklen_t length)
{
    if (coarse_slice_ms && level == SOL_SOCKET && (name == SO_SNDTIMEO || name == SO_RCVTIMEO)) {
        struct timeval tv = { coarse_slice_ms / 1000, (coarse_slice_ms % 1000) * 1000 };
        return __real_setsockopt(fd, level, name, &tv, sizeof(tv));
    }
    return __real_setsockopt(fd, level, name, value, length);
}

static void hold_dns(bool hold)
{
    pthread_mutex_lock(&dns_lock);
    dns_held = hold;
    pthread_cond_broadcast(&dns_changed);
    pthread_mutex_unlock(&dns_lock);
}

// Runs a command as the UCI Server does, including the reply to a deferred one.
static void run_command(HttpTarget *target, Message *command, Message **reply, Message **status)
{
    deferral_requested = false;
    in_target = true;
    target->parse_command(command, reply, status);
    in_target = false;
    if (deferral_requested) {
        checks++;
        if (!deferral_done(deferral_ticket, 60000)) {
            failures++;
            printf("FAIL the worker did not finish exchange %u\n", deferral_ticket);
        }
        in_target = true;
        target->deferred_reply(reply, status);
        in_target = false;
    }
}

static void target_abort(HttpTarget *target)
{
    in_target = true;
    target->abort(0);
    in_target = false;
}

static void target_reset(HttpTarget *target)
{
    in_target = true;
    target->c64_reset();
    in_target = false;
}

static void quiet_begin(void)
{
    fflush(stdout);
    saved_stdout = dup(fileno(stdout));
    int nullfd = open("/dev/null", O_WRONLY);
    if ((saved_stdout >= 0) && (nullfd >= 0)) {
        dup2(nullfd, fileno(stdout));
    }
    if (nullfd >= 0) {
        close(nullfd);
    }
}

static void quiet_end(void)
{
    if (saved_stdout >= 0) {
        fflush(stdout);
        dup2(saved_stdout, fileno(stdout));
        close(saved_stdout);
        saved_stdout = -1;
    }
}

static void dump_bytes(const char *name, const uint8_t *data, int length)
{
    printf("%s (%d bytes):\n", name, length);
    dump_hex_relative((void *)data, length);
}

static bool same_bytes(const uint8_t *a, int alen, const uint8_t *b, int blen)
{
    return (alen == blen) && ((alen == 0) || (memcmp(a, b, alen) == 0));
}

static void expect_bytes(const char *label, const char *channel, Message *msg, const uint8_t *expected, int expected_len)
{
    checks++;
    if (same_bytes(msg->message, msg->length, expected, expected_len)) {
        return;
    }

    failures++;
    printf("FAIL %s %s\n", label, channel);
    dump_bytes("expected", expected, expected_len);
    dump_bytes("actual", msg->message, msg->length);
}

static void expect_text(const char *label, const char *channel, Message *msg, const char *expected)
{
    expect_bytes(label, channel, msg, (const uint8_t *)expected, strlen(expected));
}

static void expect_empty(const char *label, const char *channel, Message *msg)
{
    expect_bytes(label, channel, msg, (const uint8_t *)"", 0);
}

static void expect_last(const char *label, Message *reply, bool expected)
{
    checks++;
    if (reply->last_part == expected) {
        return;
    }

    failures++;
    printf("FAIL %s last_part expected %d actual %d\n", label, expected ? 1 : 0, reply->last_part ? 1 : 0);
}

static void run_expect(HttpTarget *target, const char *label, Message *command,
                       const uint8_t *expected_reply, int expected_reply_len,
                       const char *expected_status)
{
    Message *reply;
    Message *status;

    quiet_begin();
    run_command(target, command, &reply, &status);
    quiet_end();
    expect_bytes(label, "reply", reply, expected_reply, expected_reply_len);
    expect_text(label, "status", status, expected_status);
    expect_last(label, reply, true);
}

static void run_expect_empty(HttpTarget *target, const char *label, Message *command, const char *expected_status)
{
    run_expect(target, label, command, (const uint8_t *)"", 0, expected_status);
}

static void run_more_expect(HttpTarget *target, const char *label,
                            const uint8_t *expected_reply, int expected_reply_len,
                            const char *expected_status)
{
    Message *reply;
    Message *status;

    quiet_begin();
    target->get_more_data(&reply, &status);
    quiet_end();
    expect_bytes(label, "reply", reply, expected_reply, expected_reply_len);
    expect_text(label, "status", status, expected_status);
    expect_last(label, reply, true);
}

static Message make_msg(uint8_t *data, int length)
{
    Message msg = { length, true, data };
    return msg;
}

static FILE *open_nested_json(void)
{
    FILE *fi = fopen("nested.json", "r");
    if (fi) {
        return fi;
    }
    return fopen("../../../target/pc/linux/test_http_target/nested.json", "r");
}

static void test_headers(HttpTarget *target)
{
    static const uint8_t handle0[] = { 0x00 };
    static const char all_headers[] =
        "Host: hackerswithstyle.se\r"
        "Accept-encoding: identity\r"
        "User-Agent: Assembly Query\r"
        "Client-Id: Ultimate\r"
        "Connection: close\r";
    static const char first_header[] = "Host: hackerswithstyle.se\r";

    run_expect(target, "identify", &c_cmd_identify, (const uint8_t *)"ULTIMATE HTTP TARGET V1.0", 25, status_ok);
    run_expect(target, "header create", &c_cmd_header_create, handle0, sizeof(handle0), status_ok);
    run_expect_empty(target, "header add accept", &c_cmd_header_add1, status_ok);
    run_expect_empty(target, "header add agent", &c_cmd_header_add2, status_ok);
    run_expect_empty(target, "header add client", &c_cmd_header_add3, status_ok);
    run_expect_empty(target, "header add connection", &c_cmd_header_add4, status_ok);
    run_expect(target, "header query", &c_cmd_header_query, (const uint8_t *)"Ultimate", 8, status_ok);
    run_expect(target, "header list all", &c_cmd_header_list1, (const uint8_t *)all_headers, strlen(all_headers), status_ok);
    run_expect(target, "header list first", &c_cmd_header_list2, (const uint8_t *)first_header, strlen(first_header), status_ok);
    run_expect_empty(target, "header list invalid handle", &c_cmd_header_list3, status_bad_cmd);
}

static void test_legacy_body_object(HttpTarget *target)
{
    static const uint8_t handle0[] = { 0x00 };
    static const uint8_t toyota[] = { HTTP_DATA_STRING, 0x06, 'T', 'o', 'y', 'o', 't', 'a' };
    static const uint8_t root_object[] = {
        HTTP_DATA_OBJECT, 0x04,
        0x05, 'w', 'i', 'd', 't', 'h',
            HTTP_DATA_INTEGER, 0xF4, 0x01, 0x00, 0x00,
        0x07, 'v', 'i', 's', 'i', 'b', 'l', 'e',
            HTTP_DATA_BOOL, 0x01,
        0x05, 't', 'i', 't', 'l', 'e',
            HTTP_DATA_STRING, 0x0E, 'C', 'o', 'm', 'm', 'o', 'd', 'o', 'r', 'e', ' ', 'I', 'n', 't', 'l',
        0x04, 'u', 's', 'e', 'r',
            HTTP_DATA_OBJECT, 0x02,
            0x04, 'c', 'a', 'r', 's',
                HTTP_DATA_ARRAY, 0x05,
                HTTP_DATA_STRING, 0x04, 'O', 'p', 'e', 'l',
                HTTP_DATA_STRING, 0x07, 'R', 'e', 'n', 'a', 'u', 'l', 't',
                HTTP_DATA_STRING, 0x06, 'T', 'o', 'y', 'o', 't', 'a',
                HTTP_DATA_STRING, 0x0A, 'M', 'i', 't', 's', 'u', 'b', 'i', 's', 'h', 'i',
                HTTP_DATA_STRING, 0x08, 'M', 'e', 'r', 'c', 'e', 'd', 'e', 's',
            0x05, 'c', 'l', 'o', 's', 'e',
                HTTP_DATA_BOOL, 0x01
    };

    run_expect(target, "body object create", &c_cmd_body_create, handle0, sizeof(handle0), status_ok);
    run_expect_empty(target, "body object add int", &c_cmd_body_add_int, status_ok);
    run_expect_empty(target, "body object add bool", &c_cmd_body_add_bool, status_ok);
    run_expect_empty(target, "body object add string", &c_cmd_body_add_str, status_ok);
    run_expect_empty(target, "body object add object", &c_cmd_body_add_obj, status_ok);
    run_expect_empty(target, "body object add array", &c_cmd_body_add_array, status_ok);
    run_expect_empty(target, "body object add car1", &c_cmd_body_add_car1, status_ok);
    run_expect_empty(target, "body object add car2", &c_cmd_body_add_car2, status_ok);
    run_expect_empty(target, "body object add car3", &c_cmd_body_add_car3, status_ok);
    run_expect_empty(target, "body object add car4", &c_cmd_body_add_car4, status_ok);
    run_expect_empty(target, "body object add car5", &c_cmd_body_add_car5, status_ok);
    run_expect_empty(target, "body object up", &c_cmd_body_up, status_ok);
    run_expect_empty(target, "body object add close", &c_cmd_body_add_bool2, status_ok);
    run_expect(target, "body object query nested string", &c_cmd_body_query1, toyota, sizeof(toyota), status_ok);
    run_expect(target, "body object query root", &c_cmd_body_queryall1, root_object, sizeof(root_object), status_ok);
    run_more_expect(target, "body object no more", (const uint8_t *)"", 0, status_no_more);
}

static void test_legacy_body_array(HttpTarget *target)
{
    static const uint8_t handle1[] = { 0x01 };
    static const uint8_t bart[] = { HTTP_DATA_STRING, 0x04, 'B', 'a', 'r', 't' };
    static const uint8_t minus20[] = { HTTP_DATA_INTEGER, 0xEC, 0xFF, 0xFF, 0xFF };
    static const uint8_t full_array[] = {
        HTTP_DATA_ARRAY, 0x03,
        HTTP_DATA_OBJECT, 0x02,
            0x04, 'u', 's', 'e', 'r',
                HTTP_DATA_STRING, 0x05, '1', '5', '4', '1', 'u',
            0x04, 'n', 'a', 'm', 'e',
                HTTP_DATA_STRING, 0x06, 'G', 'i', 'd', 'e', 'o', 'n',
        HTTP_DATA_OBJECT, 0x02,
            0x04, 'u', 's', 'e', 'r',
                HTTP_DATA_STRING, 0x07, 'b', 'v', 'l', '1', '9', '9', '9',
            0x04, 'n', 'a', 'm', 'e',
                HTTP_DATA_STRING, 0x04, 'B', 'a', 'r', 't',
        HTTP_DATA_ARRAY, 0x03,
            HTTP_DATA_INTEGER, 0xEB, 0xFF, 0xFF, 0xFF,
            HTTP_DATA_INTEGER, 0xEC, 0xFF, 0xFF, 0xFF,
            HTTP_DATA_INTEGER, 0xED, 0xFF, 0xFF, 0xFF
    };

    run_expect(target, "body array create", &c_cmd_body_create2, handle1, sizeof(handle1), status_ok);
    run_expect_empty(target, "body array add object 1", &c_cmd_body2_add_1, status_ok);
    run_expect_empty(target, "body array add user 1", &c_cmd_body2_add_2, status_ok);
    run_expect_empty(target, "body array add name 1", &c_cmd_body2_add_3, status_ok);
    run_expect_empty(target, "body array up 1", &c_cmd_body2_up_1, status_ok);
    run_expect_empty(target, "body array add object 2", &c_cmd_body2_add_4, status_ok);
    run_expect_empty(target, "body array add user 2", &c_cmd_body2_add_5, status_ok);
    run_expect_empty(target, "body array add name 2", &c_cmd_body2_add_6, status_ok);
    run_expect_empty(target, "body array up 2", &c_cmd_body2_up_2, status_ok);
    run_expect(target, "body array query bart", &c_cmd_body2_query1, bart, sizeof(bart), status_ok);
    run_expect_empty(target, "body array add nested array", &c_cmd_body2_add_7, status_ok);
    run_expect_empty(target, "body array add -21", &c_cmd_body2_add_8, status_ok);
    run_expect_empty(target, "body array add -20", &c_cmd_body2_add_9, status_ok);
    run_expect_empty(target, "body array add -19", &c_cmd_body2_add_10, status_ok);
    run_expect(target, "body array query -20", &c_cmd_body2_query2, minus20, sizeof(minus20), status_ok);
    run_expect(target, "body array query all", &c_cmd_body2_queryall, full_array, sizeof(full_array), status_ok);
    run_more_expect(target, "body array no more", (const uint8_t *)"", 0, status_no_more);
}

static void test_structured_body_add(HttpTarget *target)
{
    static uint8_t add_object_data[] = {
        0x06, HTTP_CMD_BODY_ADD, 0x00,
        0x05, 'w', 'i', 'd', 't', 'h',
            HTTP_DATA_INTEGER, 0xF4, 0x01, 0x00, 0x00,
        0x07, 'v', 'i', 's', 'i', 'b', 'l', 'e',
            HTTP_DATA_BOOL, 0x01,
        0x04, 'u', 's', 'e', 'r',
            HTTP_DATA_OBJECT, 0x01,
            0x04, 'n', 'a', 'm', 'e',
                HTTP_DATA_STRING, 0x04, 'P', 'e', 'r', 'i'
    };
    static uint8_t query_peri_data[] = { 0x06, HTTP_CMD_BODY_QUERY, 0x00, 'u', 's', 'e', 'r', '/', 'n', 'a', 'm', 'e' };
    static uint8_t create_array_data[] = { 0x06, HTTP_CMD_BODY_CREATE, HTTP_TYPE_JSON_ARRAY };
    static uint8_t add_array_data[] = {
        0x06, HTTP_CMD_BODY_ADD, 0x01,
        HTTP_DATA_OBJECT, 0x02,
            0x04, 'u', 's', 'e', 'r',
                HTTP_DATA_STRING, 0x05, '1', '5', '4', '1', 'u',
            0x04, 'n', 'a', 'm', 'e',
                HTTP_DATA_STRING, 0x06, 'G', 'i', 'd', 'e', 'o', 'n',
        HTTP_DATA_OBJECT, 0x02,
            0x04, 'u', 's', 'e', 'r',
                HTTP_DATA_STRING, 0x07, 'b', 'v', 'l', '1', '9', '9', '9',
            0x04, 'n', 'a', 'm', 'e',
                HTTP_DATA_STRING, 0x04, 'B', 'a', 'r', 't'
    };
    static uint8_t query_bart_data[] = { 0x06, HTTP_CMD_BODY_QUERY, 0x01, '%', '1', '/', 'n', 'a', 'm', 'e' };
    static const uint8_t handle0[] = { 0x00 };
    static const uint8_t handle1[] = { 0x01 };
    static const uint8_t peri[] = { HTTP_DATA_STRING, 0x04, 'P', 'e', 'r', 'i' };
    static const uint8_t bart[] = { HTTP_DATA_STRING, 0x04, 'B', 'a', 'r', 't' };

    Message add_object = make_msg(add_object_data, sizeof(add_object_data));
    Message query_peri = make_msg(query_peri_data, sizeof(query_peri_data));
    Message create_array = make_msg(create_array_data, sizeof(create_array_data));
    Message add_array = make_msg(add_array_data, sizeof(add_array_data));
    Message query_bart = make_msg(query_bart_data, sizeof(query_bart_data));

    run_expect(target, "structured body object create", &c_cmd_body_create, handle0, sizeof(handle0), status_ok);
    run_expect_empty(target, "structured body object add", &add_object, status_ok);
    run_expect(target, "structured body object query", &query_peri, peri, sizeof(peri), status_ok);

    run_expect(target, "structured body array create", &create_array, handle1, sizeof(handle1), status_ok);
    run_expect_empty(target, "structured body array add", &add_array, status_ok);
    run_expect(target, "structured body array query", &query_bart, bart, sizeof(bart), status_ok);
}

static void query_external(HttpTarget *target, const char *label, uint8_t handle,
                           const char *path, const uint8_t *expected, int expected_len)
{
    uint8_t buffer[128];
    int path_len = strlen(path);
    buffer[0] = 0x06;
    buffer[1] = HTTP_CMD_BODY_QUERY;
    buffer[2] = handle;
    memcpy(buffer + 3, path, path_len);
    Message command = make_msg(buffer, path_len + 3);
    run_expect(target, label, &command, expected, expected_len, status_ok);
}

static void command_external_empty(HttpTarget *target, const char *label, uint8_t cmd, uint8_t handle,
                                   const char *path, const char *expected_status)
{
    uint8_t buffer[128];
    int path_len = strlen(path);
    buffer[0] = 0x06;
    buffer[1] = cmd;
    buffer[2] = handle;
    memcpy(buffer + 3, path, path_len);
    Message command = make_msg(buffer, path_len + 3);
    run_expect_empty(target, label, &command, expected_status);
}

static void add_external_name(HttpTarget *target, uint8_t handle)
{
    uint8_t buffer[] = { 0x06, HTTP_CMD_BODY_ADD_STRING, handle, 0x04, 'n', 'a', 'm', 'e', 0x06, 'G', 'i', 'd', 'e', 'o', 'n' };
    Message command = make_msg(buffer, sizeof(buffer));
    run_expect_empty(target, "external add name", &command, status_ok);
}

static void test_external_json(HttpTarget *target)
{
    static const uint8_t chocolate[] = { HTTP_DATA_STRING, 0x09, 'C', 'h', 'o', 'c', 'o', 'l', 'a', 't', 'e' };
    static const uint8_t gideon[] = { HTTP_DATA_STRING, 0x06, 'G', 'i', 'd', 'e', 'o', 'n' };

    FILE *fi = open_nested_json();
    checks++;
    if (!fi) {
        failures++;
        printf("FAIL external json open nested.json\n");
        return;
    }

    char *json_body = new char[4096];
    int size = fread(json_body, 1, 4096, fi);
    fclose(fi);

    uint8_t handle = 0xFF;
    quiet_begin();
    int tokens = target->create_body_from_json(json_body, size, &handle);
    quiet_end();
    delete[] json_body;

    checks++;
    if ((tokens < 0) || (handle >= MAX_HTTP_HANDLES)) {
        failures++;
        printf("FAIL external json create body tokens=%d handle=%d\n", tokens, handle);
        return;
    }

    query_external(target, "external query chocolate 1", handle, "%1/topping%3/type", chocolate, sizeof(chocolate));
    query_external(target, "external query chocolate 2", handle, "%1/topping/%3/type", chocolate, sizeof(chocolate));
    query_external(target, "external query chocolate 3", handle, "%2/batters/batter/%1/type", chocolate, sizeof(chocolate));
    query_external(target, "external query chocolate 4", handle, "%2/batters/batter[1]/type", chocolate, sizeof(chocolate));
    command_external_empty(target, "external remove blueberry type", HTTP_CMD_BODY_REMOVE, handle, "%0/batters/batter[2]/type", status_ok);
    command_external_empty(target, "external remove blueberry entry", HTTP_CMD_BODY_REMOVE, handle, "%0/batters/batter[2]", status_ok);
    command_external_empty(target, "external move batters", HTTP_CMD_BODY_MOVE, handle, "%1/batters", status_ok);
    add_external_name(target, handle);
    query_external(target, "external query added name", handle, "%1/batters/name", gideon, sizeof(gideon));
    command_external_empty(target, "external delete object", HTTP_CMD_BODY_REMOVE, handle, "%1", status_ok);
}

static void test_body_removal(HttpTarget *target)
{
    static const uint8_t gideon[] = { HTTP_DATA_STRING, 6, 'G', 'i', 'd', 'e', 'o', 'n' };
    const char *removed[] = { "branch/child", "branch", "sibling", "items[0]" };
    const char *selected[] = { "branch/child", "branch/child", "branch/child", "items[0]" };
    const char *destination[] = { "branch/name", "name", "branch/child/name", "items[0]/name" };
    for (unsigned i = 0; i < sizeof(removed) / sizeof(removed[0]); ++i) {
        char json[] = "{\"branch\":{\"child\":{}},\"sibling\":{},\"items\":[{}]}";
        uint8_t handle = 0xFF;
        target->create_body_from_json(json, sizeof(json) - 1, &handle);
        command_external_empty(target, "select editing position", HTTP_CMD_BODY_MOVE, handle, selected[i], status_ok);
        command_external_empty(target, "delete selected node, ancestor or sibling", HTTP_CMD_BODY_REMOVE, handle, removed[i], status_ok);
        if (i == 3) {
            // Deleting an array element should leave its containing array selected.
            uint8_t data[] = { 6, HTTP_CMD_BODY_ADD_OBJECT, handle, 0 };
            Message command = make_msg(data, sizeof(data));
            run_expect_empty(target, "append after deleting array selection", &command, status_ok);
        }
        add_external_name(target, handle);
        query_external(target, "edit after deletion reaches surviving parent", handle, destination[i], gideon, sizeof(gideon));
        command_external_empty(target, "free navigation body", HTTP_CMD_BODY_FREE, handle, "", status_ok);
    }
}

static void test_free_all(HttpTarget *target)
{
    // After test_external_json: headers[0] and bodies[0..2] are all allocated.
    // FREE_ALL must release all of them.
    static const uint8_t handle0[] = { 0x00 };
    static const uint8_t handle1[] = { 0x01 };

    run_expect_empty(target, "free all",              &c_cmd_free_all,       status_ok);
    // All slots freed: next allocations start from handle 0.
    run_expect(target, "free all: header create",     &c_cmd_header_create,  handle0, sizeof(handle0), status_ok);
    run_expect(target, "free all: body create",       &c_cmd_body_create,    handle0, sizeof(handle0), status_ok);
    run_expect(target, "free all: second header",     &c_cmd_header_create,  handle1, sizeof(handle1), status_ok);
    // FREE_ALL on already-allocated slots must also return OK.
    run_expect_empty(target, "free all: second call", &c_cmd_free_all,       status_ok);
    // All slots freed again: first allocation returns handle 0.
    run_expect(target, "free all: confirm header",    &c_cmd_header_create,  handle0, sizeof(handle0), status_ok);
    run_expect(target, "free all: confirm body",      &c_cmd_body_create,    handle0, sizeof(handle0), status_ok);
    // Leave clean for the next test.
    run_expect_empty(target, "free all: final cleanup", &c_cmd_free_all,     status_ok);
}

static void test_body_clear(HttpTarget *target)
{
    // test_free_all leaves all slots empty, so handle numbers are predictable.
    static const uint8_t handle0[] = { 0x00 };
    static const uint8_t handle1[] = { 0x01 };

    // --- Binary body: clear resets accumulated data, handle remains valid ---

    static uint8_t bin_create_data[] = { 0x06, HTTP_CMD_BODY_CREATE, HTTP_TYPE_BINARY };
    static uint8_t bin_add_data[]    = { 0x06, HTTP_CMD_BODY_ADD_BINARY, 0x00,
                                         0xDE, 0xAD, 0xBE, 0xEF };
    static uint8_t bin_clear_data[]  = { 0x06, HTTP_CMD_BODY_CLEAR, 0x00 };
    Message create_binary = make_msg(bin_create_data, sizeof(bin_create_data));
    Message add_binary    = make_msg(bin_add_data,    sizeof(bin_add_data));
    Message clear_binary  = make_msg(bin_clear_data,  sizeof(bin_clear_data));

    run_expect(target, "body clear: binary create",   &create_binary, handle0, sizeof(handle0), status_ok);
    run_expect_empty(target, "body clear: binary add",          &add_binary,    status_ok);
    run_expect_empty(target, "body clear: binary clear",        &clear_binary,  status_ok);
    // Handle is still valid; re-adding binary data after clear must succeed.
    run_expect_empty(target, "body clear: binary re-add",       &add_binary,    status_ok);

    // --- JSON object body: clear resets to empty root object ---

    // Expected query result before clear: { "count": 1 }
    static const uint8_t count_obj[] = {
        HTTP_DATA_OBJECT, 0x01,
        0x05, 'c', 'o', 'u', 'n', 't',
        HTTP_DATA_INTEGER, 0x01, 0x00, 0x00, 0x00
    };
    // Expected query result after clear: { }
    static const uint8_t empty_obj[] = { HTTP_DATA_OBJECT, 0x00 };

    // JSON OBJ is type 0x02, matching c_cmd_body_create
    static uint8_t json_add_data[]   = { 0x06, HTTP_CMD_BODY_ADD_INT, 0x01,
                                          0x05, 'c', 'o', 'u', 'n', 't', 0x01 };
    static uint8_t json_query_data[] = { 0x06, HTTP_CMD_BODY_QUERY, 0x01 };
    static uint8_t json_clear_data[] = { 0x06, HTTP_CMD_BODY_CLEAR, 0x01 };
    Message add_count     = make_msg(json_add_data,   sizeof(json_add_data));
    Message query_root    = make_msg(json_query_data, sizeof(json_query_data));
    Message clear_json    = make_msg(json_clear_data, sizeof(json_clear_data));

    run_expect(target, "body clear: json create",              &c_cmd_body_create, handle1, sizeof(handle1), status_ok);
    run_expect_empty(target, "body clear: json add count",     &add_count,    status_ok);
    run_expect(target, "body clear: json query before clear",  &query_root,   count_obj, sizeof(count_obj), status_ok);
    run_expect_empty(target, "body clear: json clear",         &clear_json,   status_ok);
    run_expect(target, "body clear: json query after clear",   &query_root,   empty_obj, sizeof(empty_obj), status_ok);
    run_more_expect(target, "body clear: json no more",        (const uint8_t *)"", 0, status_no_more);

    // --- Error case: clearing an unallocated handle returns BAD REQUEST ---

    static uint8_t clear_bad_data[] = { 0x06, HTTP_CMD_BODY_CLEAR, 0x0F }; // handle 15: not allocated
    Message clear_bad = make_msg(clear_bad_data, sizeof(clear_bad_data));
    run_expect_empty(target, "body clear: invalid handle", &clear_bad, status_bad_req);
}

static void test_integer_widths(HttpTarget *target)
{
    char json[] = "{}";
    uint8_t handle = 0xFF;
    target->create_body_from_json(json, sizeof(json) - 1, &handle);
    for (int width = 1; width <= 4; ++width) {
        // Zero, maximum positive, minimum negative, and -1 at each wire width.
        for (int boundary = 0; boundary < 4; ++boundary) {
            uint8_t data[] = { 6, HTTP_CMD_BODY_ADD_INT, handle, 1, 'n', 0, 0, 0, 0 };
            memset(data + 5, boundary == 1 || boundary == 3 ? 0xFF : 0, width);
            data[4 + width] = boundary == 1 ? 0x7F : boundary == 2 ? 0x80 : boundary == 3 ? 0xFF : 0;
            Message command = make_msg(data, 5 + width);
            run_expect_empty(target, "add signed integer boundary", &command, status_ok);
            uint8_t expected[] = { HTTP_DATA_INTEGER, 0, 0, 0, 0 };
            memset(expected + 1, boundary >= 2 ? 0xFF : 0, 4);
            memcpy(expected + 1, data + 5, width);
            query_external(target, "integer sign extension", handle, "n", expected, sizeof(expected));
        }
    }
    command_external_empty(target, "free integer body", HTTP_CMD_BODY_FREE, handle, "", status_ok);
}

static void run_network_smoke(HttpTarget *target)
{
    Message *reply;
    Message *status;

    printf("Running optional network smoke test.\n");
    run_command(target, &c_exchange_raw, &reply, &status);
    printf("raw exchange status: %.*s\n", status->length, status->message);
    while(!reply->last_part) {
        target->get_more_data(&reply, &status);
    }

    run_command(target, &c_exchange, &reply, &status);
    printf("object exchange status: %.*s\n", status->length, status->message);
}

class LoopbackEndpoint
{
    int socket_fd;
    uint16_t bound_port;

    LoopbackEndpoint(const LoopbackEndpoint&);
    LoopbackEndpoint& operator=(const LoopbackEndpoint&);
public:
    LoopbackEndpoint() : socket_fd(socket(AF_INET, SOCK_STREAM, 0)), bound_port(0)
    {
        struct sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t length = sizeof(address);
        if (socket_fd >= 0 && bind(socket_fd, (struct sockaddr *)&address, length) == 0 &&
            getsockname(socket_fd, (struct sockaddr *)&address, &length) == 0) {
            bound_port = ntohs(address.sin_port);
        }
    }

    ~LoopbackEndpoint()
    {
        if (socket_fd >= 0) {
            close(socket_fd);
        }
    }

    uint16_t port() const { return bound_port; }
    // Set before listening, so that the accepted connection inherits it.
    bool set_receive_buffer(int size)
    {
        return setsockopt(socket_fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size)) == 0;
    }
    bool start_listening() { return listen(socket_fd, 1) == 0; }
    int accept_connection() { return accept(socket_fd, NULL, NULL); }
};

class ResponsePeer
{
    LoopbackEndpoint endpoint;
    pid_t child;

    ResponsePeer(const ResponsePeer&);
    ResponsePeer& operator=(const ResponsePeer&);
public:
    // With piece > 0, the response goes out piece bytes at a time, gap_us apart.
    // With hold_ms > 0, the connection stays open that long after the last byte.
    ResponsePeer(const char *response, int response_length = -1, int piece = 0, int gap_us = 0, int hold_ms = 0) : child(-1)
    {
        if (!endpoint.port() || !endpoint.start_listening()) {
            return;
        }
        child = fork();
        if (child == 0) {
            alarm(10);
            int client = endpoint.accept_connection();
            char request[1024] = {};
            int used = 0;
            while (client >= 0 && used < (int)sizeof(request) - 1 &&
                   !strstr(request, "\r\n\r\n")) {
                int n = recv(client, request + used, sizeof(request) - 1 - used, 0);
                if (n <= 0) {
                    _exit(2);
                }
                used += n;
            }
            if (client < 0 || !strstr(request, "\r\n\r\n")) {
                _exit(3);
            }
            size_t sent = 0, length = response_length < 0 ? strlen(response) : response_length;
            while (sent < length) {
                size_t now = length - sent;
                if (piece > 0 && now > (size_t)piece) {
                    now = piece;
                }
                int n = send(client, response + sent, now, MSG_NOSIGNAL);
                if (n <= 0) {
                    _exit(4);
                }
                sent += n;
                if (piece > 0 && sent < length) {
                    usleep(gap_us);
                }
            }
            if (hold_ms > 0) { // a keep-alive server: the reply is sent, the connection stays open
                usleep(hold_ms * 1000);
            }
            shutdown(client, SHUT_WR);
            close(client);
            _exit(0);
        }
    }

    ~ResponsePeer()
    {
        if (child > 0) {
            kill(child, SIGKILL);
            waitpid(child, NULL, 0);
        }
    }

    uint16_t port() const { return child > 0 ? endpoint.port() : 0; }
    bool completed()
    {
        if (child <= 0) {
            return false;
        }
        int status;
        pid_t result = waitpid(child, &status, 0);
        if (result != child) {
            return false;
        }
        child = -1;
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
};

static int open_descriptor_count(void)
{
    DIR *directory = opendir("/proc/self/fd");
    if (!directory) {
        return -1;
    }
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(directory)) != NULL) {
        if (entry->d_name[0] != '.') {
            count++;
        }
    }
    closedir(directory);
    return count;
}

static void expect_descriptor_count(const char *label, int expected)
{
    int actual = open_descriptor_count();
    checks++;
    if (actual < 0 || actual != expected) {
        failures++;
        printf("FAIL %s: expected %d descriptors, got %d\n", label, expected, actual);
    }
}

static void test_connect_cleanup(void)
{
    // Keep the port bound but not listening: no other process can claim it.
    LoopbackEndpoint endpoint;
    int baseline = open_descriptor_count();
    checks++;
    if (!endpoint.port() || baseline < 0) {
        failures++;
        printf("FAIL connect cleanup: cannot prepare loopback port or count descriptors\n");
        return;
    }

    for (int attempt = 0; attempt < 64; ++attempt) {
        {
            HttpRequest request;
            quiet_begin();
            int result = request.connect_to_server("127.0.0.1", endpoint.port());
            quiet_end();
            checks++;
            if (result != -1) {
                failures++;
                printf("FAIL refused connection %d: expected -1, got %d\n", attempt, result);
            }
            expect_descriptor_count("refused connection releases socket immediately", baseline);
        }
        expect_descriptor_count("failed request destruction leaves no socket", baseline);
    }

    // A closed descriptor can be reused before request destruction. Keep a new
    // descriptor alive across that destruction to catch stale socket ownership.
    int guard_fd = -1;
    {
        HttpRequest request;
        int result = request.connect_to_server("127.0.0.1", endpoint.port());
        checks++;
        if (result != -1) {
            failures++;
            printf("FAIL descriptor reuse: expected a refused connection\n");
        }
        guard_fd = open("/dev/null", O_RDONLY);
        checks++;
        if (guard_fd < 0) {
            failures++;
            printf("FAIL descriptor reuse: cannot open guard descriptor\n");
        }
    }
    checks++;
    if (guard_fd < 0 || fcntl(guard_fd, F_GETFD) < 0) {
        failures++;
        printf("FAIL failed request destruction closed an unrelated descriptor\n");
    }
    if (guard_fd >= 0) {
        close(guard_fd);
    }
    expect_descriptor_count("descriptor reuse leaves no socket", baseline);

    checks++;
    if (!endpoint.start_listening()) {
        failures++;
        printf("FAIL connect cleanup: cannot listen on loopback port\n");
        return;
    }
    {
        HttpRequest request;
        quiet_begin();
        int connected = request.connect_to_server("127.0.0.1", endpoint.port());
        quiet_end();
        checks++;
        if (connected < 0 || fcntl(connected, F_GETFD) < 0) {
            failures++;
            printf("FAIL successful connection must retain an open socket\n");
        }
        expect_descriptor_count("successful request owns one socket", baseline + 1);
    }
    expect_descriptor_count("successful request destruction releases socket", baseline);
}

static void test_response_completion(HttpTarget *target, int selected)
{
    const char *responses[] = {
        "",
        "HTTP/1.1 200 OK\r\nContent-Len",
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nab",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nab",
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK",
        "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n",
    };
    int baseline = open_descriptor_count();
    for (unsigned i = 0; i < sizeof(responses) / sizeof(responses[0]); ++i) {
        if (selected >= 0 && (int)i != selected) {
            continue;
        }
        // Exercise both target-6 exchange forms, followed by a successful recovery.
        for (int raw = 0; raw <= 1; ++raw) {
            for (int recovery = 0; recovery <= 1; ++recovery) {
                const char *response = recovery ?
                    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n{}" : responses[i];
                {
                    ResponsePeer peer(response);
                    checks++;
                    if (!peer.port()) {
                        failures++;
                        printf("FAIL response peer setup\n");
                        return;
                    }
                    run_expect_empty(target, "reset response fixture", &c_cmd_free_all, status_ok);
                    uint8_t create[128] = { 6, HTTP_CMD_HEADER_CREATE, 1 };
                    int length = snprintf((char *)create + 3, sizeof(create) - 3,
                                          "http://127.0.0.1:%u/", peer.port());
                    Message command = make_msg(create, length + 3);
                    const uint8_t handle[] = { 0 };
                    run_expect(target, "create response header", &command, handle, 1, status_ok);
                    Message *reply, *status;
                    quiet_begin();
                    run_command(target, raw ? &c_exchange_raw : &c_exchange, &reply, &status);
                    quiet_end();
                    char label[64];
                    snprintf(label, sizeof(label), "response case %u raw=%d recovery=%d", i, raw, recovery);
                    if (!recovery && i < 4) {
                        expect_empty(label, "reply", reply);
                        expect_text(label, "status", status, "503 SERVICE UNAVAILABLE");
                    } else if (raw) {
                        expect_bytes(label, "body", reply, (const uint8_t *)(recovery ? "{}" : i == 4 ? "OK" : ""),
                                     recovery || i == 4 ? 2 : 0);
                        int header_size = strstr(response, "\r\n\r\n") - response + 4;
                        expect_bytes(label, "status", status, (const uint8_t *)response, header_size);
                    } else if (recovery) {
                        const uint8_t handles[] = { 1, 0 };
                        expect_bytes(label, "handles", reply, handles, sizeof(handles));
                        expect_text(label, "status", status, "200 OK");
                    } else {
                        expect_empty(label, "reply", reply);
                        expect_text(label, "status", status, "400 NO VALID JSON");
                    }
                    expect_last(label, reply, true);
                    checks++;
                    if (!peer.completed()) {
                        failures++;
                        printf("FAIL %s peer did not finish\n", label);
                    }
                    run_expect_empty(target, "release response fixture", &c_cmd_free_all, status_ok);
                }
                expect_descriptor_count("response releases sockets", baseline);
            }
        }
    }
}

static void begin_raw_response(HttpTarget *target, ResponsePeer& peer, Message **reply, Message **status)
{
    uint8_t create[128] = { 6, HTTP_CMD_HEADER_CREATE, 1 };
    int length = snprintf((char *)create + 3, sizeof(create) - 3,
                          "http://127.0.0.1:%u/", peer.port());
    Message command = make_msg(create, length + 3);
    const uint8_t handle[] = { 0 };
    run_expect(target, "create loopback header", &command, handle, 1, status_ok);
    quiet_begin();
    run_command(target, &c_exchange_raw, reply, status);
    quiet_end();
}

static void test_header_boundaries(HttpTarget *target)
{
    const int sizes[] = { 32, 894, 895, 896, 1000 };
    int baseline = open_descriptor_count();
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        char value[1001];
        for (int j = 0; j < sizes[i]; ++j) {
            value[j] = 'a' + j % 26;
        }
        value[sizes[i]] = 0;
        char response[1200], listed[1100];
        snprintf(response, sizeof(response),
                 "HTTP/1.1 200 OK\r\nX-Long: %s\r\nContent-Length: 2\r\n\r\n{}", value);
        {
            ResponsePeer peer(response);
            checks++;
            if (!peer.port()) {
                failures++;
                printf("FAIL header boundary peer setup\n");
                return;
            }
            run_expect_empty(target, "reset header fixture", &c_cmd_free_all, status_ok);
            uint8_t create[128] = { 6, HTTP_CMD_HEADER_CREATE, 1 };
            int length = snprintf((char *)create + 3, sizeof(create) - 3,
                                  "http://127.0.0.1:%u/", peer.port());
            Message command = make_msg(create, length + 3);
            const uint8_t handle[] = { 0 }, handles[] = { 1, 0 };
            run_expect(target, "create header fixture", &command, handle, 1, status_ok);
            run_expect(target, "exchange header fixture", &c_exchange, handles, 2, "200 OK");

            uint8_t query[] = { 6, HTTP_CMD_HEADER_QUERY, 1, 'X', '-', 'L', 'o', 'n', 'g' };
            command = make_msg(query, sizeof(query));
            char label[64];
            snprintf(label, sizeof(label), "query %d-byte header", sizes[i]);
            run_expect(target, label, &command, (const uint8_t *)value,
                       sizes[i] < 895 ? sizes[i] : 895, status_ok);

            for (int index = 0; index <= 1; ++index) {
                int count = snprintf(listed, sizeof(listed), "X-Long: %s\r%s", value,
                                     index ? "" : "Content-Length: 2\r");
                uint8_t list[] = { 6, HTTP_CMD_HEADER_LIST, 1, (uint8_t)index };
                command = make_msg(list, sizeof(list));
                // Listing reads one existing 800-byte stream block.
                run_expect(target, index ? "list one long header" : "list all long headers",
                           &command, (const uint8_t *)listed, count < 800 ? count : 800, status_ok);
            }
            checks++;
            if (!peer.completed()) {
                failures++;
                printf("FAIL header boundary peer did not finish\n");
            }
            run_expect_empty(target, "release header fixture", &c_cmd_free_all, status_ok);
        }
        expect_descriptor_count("header boundary sockets released", baseline);
    }
}

static void test_response_boundaries(HttpTarget *target)
{
    const int sizes[] = { 894, 895, 896, 1790, 2048 };
    int baseline = open_descriptor_count();
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        for (int header_size = 254; header_size <= 256; ++header_size) {
            char response[4096];
            int prefix = snprintf(response, sizeof(response),
                                  "HTTP/1.1 200 OK\r\nContent-Length: %d\r\nX-Pad: ", sizes[i]);
            memset(response + prefix, 'p', header_size - prefix - 4);
            memcpy(response + header_size - 4, "\r\n\r\n", 4);
            for (int j = 0; j < sizes[i]; ++j) {
                response[header_size + j] = (char)(j & 255);
            }
            {
                ResponsePeer peer(response, header_size + sizes[i]);
                checks++;
                if (!peer.port()) {
                    failures++;
                    printf("FAIL boundary peer setup\n");
                    return;
                }
                run_expect_empty(target, "reset boundary fixture", &c_cmd_free_all, status_ok);
                Message *reply, *status;
                begin_raw_response(target, peer, &reply, &status);
                expect_bytes("raw header boundary", "status", status,
                             (const uint8_t *)response, header_size < 255 ? header_size : 255);
                int received = 0;
                for (int block = 0; block < 5; ++block) {
                    int count = sizes[i] - received;
                    if (count > 895) {
                        count = 895;
                    }
                    expect_bytes("raw body boundary", "reply", reply,
                                 (const uint8_t *)response + header_size + received, count);
                    expect_last("raw boundary continuation", reply, count < 895);
                    received += count;
                    if (count < 895) {
                        break;
                    }
                    quiet_begin();
                    target->get_more_data(&reply, &status);
                    quiet_end();
                    expect_text("continuation status", "status", status, status_ok);
                }
                run_more_expect(target, "boundary exhausted", (const uint8_t *)"", 0, status_no_more);
                checks++;
                if (!peer.completed()) {
                    failures++;
                    printf("FAIL boundary peer did not finish\n");
                }
                run_expect_empty(target, "release boundary fixture", &c_cmd_free_all, status_ok);
            }
            expect_descriptor_count("boundary sockets released", baseline);
        }
    }
}

static void test_response_cleanup(HttpTarget *target)
{
    int baseline = open_descriptor_count();
    for (int reset = 0; reset <= 1; ++reset) {
        for (int repeat = 0; repeat < 4; ++repeat) {
            char response[1200];
            int header = snprintf(response, sizeof(response),
                                  "HTTP/1.1 200 OK\r\nContent-Length: 1024\r\n\r\n");
            memset(response + header, 'x', 1024);
            {
                ResponsePeer peer(response, header + 1024);
                checks++;
                if (!peer.port()) {
                    failures++;
                    printf("FAIL cleanup peer setup\n");
                    return;
                }
                run_expect_empty(target, "reset cleanup fixture", &c_cmd_free_all, status_ok);
                const uint8_t handle[] = { 0 };
                run_expect(target, "create owned body", &c_cmd_body_create, handle, 1, status_ok);
                Message *reply, *status;
                begin_raw_response(target, peer, &reply, &status);
                expect_last("unread response before cleanup", reply, false);
                checks++;
                if (!peer.completed()) {
                    failures++;
                    printf("FAIL cleanup peer did not finish\n");
                }
                // The peer's listening socket stays owned by the fixture.
                if (reset) {
                    target->c64_reset();
                    target->c64_reset();
                } else {
                    run_expect_empty(target, "free pending exchange", &c_cmd_free_all, status_ok);
                    run_expect_empty(target, "free twice", &c_cmd_free_all, status_ok);
                }
                expect_descriptor_count("cleanup closes pending socket", baseline + 1);
                run_more_expect(target, "cleanup discards unread bytes", (const uint8_t *)"", 0, status_no_more);
                run_expect_empty(target, "old header invalid", &c_cmd_header_query, status_bad_cmd);
                run_expect_empty(target, "old body invalid", &c_cmd_body_queryall1, status_bad_req);
                run_expect(target, "reuse body slot zero", &c_cmd_body_create, handle, 1, status_ok);
                run_expect(target, "reuse header slot zero", &c_cmd_header_create, handle, 1, status_ok);
                // Also release state when running the regression against the broken baseline.
                target->abort(0);
                run_expect_empty(target, "release cleanup fixture", &c_cmd_free_all, status_ok);
            }
            expect_descriptor_count("cleanup fixture releases sockets", baseline);
        }
    }
}

// A server that reads slowly, as the printer in #1039 did: a small receive
// window, and a pause before it starts reading. The request is far larger than
// what the two socket buffers hold, so the sender has to wait for the reader.
class SlowReader
{
    LoopbackEndpoint endpoint;
    pid_t child;

    SlowReader(const SlowReader&);
    SlowReader& operator=(const SlowReader&);
public:
    // pause_us < 0: accept the connection, then never read from it.
    SlowReader(int expected_length, int pause_us = 500000) : child(-1)
    {
        if (!endpoint.port() || !endpoint.set_receive_buffer(4096) || !endpoint.start_listening()) {
            return;
        }
        child = fork();
        if (child == 0) {
            alarm(20);
            int client = endpoint.accept_connection();
            if (client < 0) {
                _exit(2);
            }
            if (pause_us < 0) {
                pause();
            } else {
                usleep(pause_us);
            }
            uint8_t buffer[4096];
            int received = 0;
            int n;
            while ((n = recv(client, buffer, sizeof(buffer), 0)) > 0) {
                for (int i = 0; i < n; i++) {
                    if (buffer[i] != (uint8_t)(received + i)) {
                        _exit(3);
                    }
                }
                received += n;
            }
            close(client);
            _exit(received == expected_length ? 0 : 4);
        }
    }

    ~SlowReader()
    {
        if (child > 0) {
            kill(child, SIGKILL);
            waitpid(child, NULL, 0);
        }
    }

    uint16_t port() const { return child > 0 ? endpoint.port() : 0; }
    // 0 when the reader got every byte in order; otherwise its exit code.
    int result()
    {
        if (child <= 0) {
            return -1;
        }
        int status;
        pid_t result = waitpid(child, &status, 0);
        child = -1;
        if (result <= 0 || !WIFEXITED(status)) {
            return -1;
        }
        return WEXITSTATUS(status);
    }
};

static void test_slow_receiver(void)
{
    const int length = 4 * 1024 * 1024;
    SlowReader reader(length);
    checks++;
    if (!reader.port()) {
        failures++;
        printf("FAIL slow receiver: cannot start the loopback reader\n");
        return;
    }

    StreamRamFile request(4096);
    uint8_t block[256];
    for (int i = 0; i < (int)sizeof(block); i++) {
        block[i] = (uint8_t)i;
    }
    for (int i = 0; i < length; i += sizeof(block)) {
        request.write(block, sizeof(block));
    }

    int sent;
    {
        HttpRequest exchange;
        quiet_begin();
        int connected = exchange.connect_to_server("127.0.0.1", reader.port());
        quiet_end();
        checks++;
        if (connected < 0) {
            failures++;
            printf("FAIL slow receiver: cannot connect\n");
            return;
        }
        sent = exchange.send_request(&request);
    } // closes the connection, so the reader sees the end

    checks++;
    if (sent != 0) {
        failures++;
        printf("FAIL slow receiver: send_request returned %d\n", sent);
    }
    int result = reader.result();
    checks++;
    if (result != 0) {
        failures++;
        printf("FAIL slow receiver: the reader did not get all %d bytes in order (exit %d)\n", length, result);
    }
}

static long elapsed_ms(const struct timespec& since)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - since.tv_sec) * 1000 + (now.tv_nsec - since.tv_nsec) / 1000000;
}

// A server that takes the connection and then stops reading. The request must
// fail after HTTP_REQUEST_TIMEOUT_MS instead of waiting for it forever.
static void test_stalled_receiver(void)
{
    const int length = 4 * 1024 * 1024;
    SlowReader reader(length, -1);
    checks++;
    if (!reader.port()) {
        failures++;
        printf("FAIL stalled receiver: cannot start the loopback reader\n");
        return;
    }

    StreamRamFile request(4096);
    uint8_t block[256] = {};
    for (int i = 0; i < length; i += sizeof(block)) {
        request.write(block, sizeof(block));
    }

    HttpRequest exchange;
    quiet_begin();
    int connected = exchange.connect_to_server("127.0.0.1", reader.port());
    quiet_end();
    checks++;
    if (connected < 0) {
        failures++;
        printf("FAIL stalled receiver: cannot connect\n");
        return;
    }
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int sent = exchange.send_request(&request);
    long ms = elapsed_ms(start);
    checks++;
    if (sent >= 0) {
        failures++;
        printf("FAIL stalled receiver: send_request returned %d, expected a failure\n", sent);
    }
    checks++;
    if (ms < HTTP_REQUEST_TIMEOUT_MS / 2 || ms > HTTP_REQUEST_TIMEOUT_MS * 3) {
        failures++;
        printf("FAIL stalled receiver: gave up after %d ms, timeout is %d ms\n", (int)ms, HTTP_REQUEST_TIMEOUT_MS);
    }
}

// The limit is a time, not a number of slices: with slices of a second, a stalled send
// must still give up after HTTP_REQUEST_TIMEOUT_MS, not after ten times that.
static void test_stalled_receiver_coarse_slices(void)
{
    coarse_slice_ms = 1000;
    test_stalled_receiver();
    coarse_slice_ms = 0;
}

// A server that reads the request and never answers. The response must fail
// after HTTP_REQUEST_TIMEOUT_MS instead of waiting for it forever.
static void test_silent_server(void)
{
    LoopbackEndpoint endpoint;
    checks++;
    if (!endpoint.port() || !endpoint.start_listening()) {
        failures++;
        printf("FAIL silent server: cannot listen on loopback\n");
        return;
    }
    pid_t child = fork();
    checks++;
    if (child < 0) {
        failures++;
        printf("FAIL silent server: cannot start the loopback server\n");
        return;
    }
    if (child == 0) {
        alarm(20);
        int client = endpoint.accept_connection();
        char request[256];
        while (client >= 0 && recv(client, request, sizeof(request), 0) > 0) {
            // read on until the client gives up and closes
        }
        _exit(0);
    }

    StreamRamFile request(512);
    request.format("GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");

    {
        HttpRequest exchange;
        quiet_begin();
        int connected = exchange.connect_to_server("127.0.0.1", endpoint.port());
        int sent = (connected >= 0) ? exchange.send_request(&request) : -1;
        quiet_end();
        checks++;
        if (sent != 0) {
            failures++;
            printf("FAIL silent server: cannot send the request\n");
        } else {
            struct timespec start;
            clock_gettime(CLOCK_MONOTONIC, &start);
            quiet_begin();
            bool received = exchange.recv_response();
            quiet_end();
            long ms = elapsed_ms(start);
            checks++;
            if (received) {
                failures++;
                printf("FAIL silent server: recv_response reported a response\n");
            }
            checks++;
            if (ms < HTTP_REQUEST_TIMEOUT_MS / 2 || ms > HTTP_REQUEST_TIMEOUT_MS * 3) {
                failures++;
                printf("FAIL silent server: gave up after %d ms, timeout is %d ms\n", (int)ms, HTTP_REQUEST_TIMEOUT_MS);
            }
        }
    }
    if (child > 0) {
        kill(child, SIGKILL);
        waitpid(child, NULL, 0);
    }
}


// --- The exchange runs on the target's worker (command_defer) -------------------------

// A server that reads the request and then says nothing until the client goes away.
class SilentPeer
{
    LoopbackEndpoint endpoint;
    pid_t child;

    SilentPeer(const SilentPeer&);
    SilentPeer& operator=(const SilentPeer&);
public:
    SilentPeer() : child(-1)
    {
        if (!endpoint.port() || !endpoint.start_listening()) {
            return;
        }
        child = fork();
        if (child == 0) {
            alarm(20);
            int client = endpoint.accept_connection();
            char request[256];
            while (client >= 0 && recv(client, request, sizeof(request), 0) > 0) {
            }
            _exit(0);
        }
    }
    ~SilentPeer()
    {
        if (child > 0) {
            kill(child, SIGKILL);
            waitpid(child, NULL, 0);
        }
    }
    uint16_t port() const { return child > 0 ? endpoint.port() : 0; }
};

static uint8_t create_header(HttpTarget *target, uint16_t port)
{
    uint8_t create[128] = { 6, HTTP_CMD_HEADER_CREATE, 1 };
    int length = snprintf((char *)create + 3, sizeof(create) - 3, "http://127.0.0.1:%u/", port);
    Message command = make_msg(create, length + 3);
    Message *reply, *status;
    quiet_begin();
    run_command(target, &command, &reply, &status);
    quiet_end();
    return reply->length == 1 ? reply->message[0] : 0xFF;
}

static long since_ms(const struct timespec& since)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (now.tv_sec - since.tv_sec) * 1000 + (now.tv_nsec - since.tv_nsec) / 1000000;
}

static void expect_within(const char *label, long ms, long limit)
{
    checks++;
    printf("%s %s: %d ms (limit %d)\n", ms > limit ? "FAIL" : "ok", label, (int)ms, (int)limit);
    if (ms > limit) {
        failures++;
    }
}

// Starts an exchange to a server that stalls it, aborts it while it waits, and runs a
// second exchange on the worker. The UCI Server task must be free at once, the abort
// must not wait, the worker must drop the stalled exchange within a slice, and the
// stalled exchange must never report a result.
static void abort_stalled_exchange(HttpTarget *target, const char *label, uint8_t stalled_header,
                                   uint8_t stalled_body)
{
    ResponsePeer good("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK");
    uint8_t good_header = create_header(target, good.port());
    checks++;
    if (!good.port() || stalled_header == 0xFF || good_header == 0xFF) {
        failures++;
        printf("FAIL %s: fixture setup\n", label);
        return;
    }
    uint8_t stalled_exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, stalled_header, stalled_body };
    uint8_t good_exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, good_header, 0xFF };
    Message stalled_command = make_msg(stalled_exchange, sizeof(stalled_exchange));
    Message good_command = make_msg(good_exchange, sizeof(good_exchange));
    Message *reply, *status;
    char what[96];

    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    deferral_requested = false;
    quiet_begin();
    target->parse_command(&stalled_command, &reply, &status);
    quiet_end();
    snprintf(what, sizeof(what), "%s: the exchange leaves the UCI Server task", label);
    expect_within(what, since_ms(start), 250);
    uint32_t stalled_ticket = deferral_requested ? deferral_ticket : 0;

    usleep(300000); // the worker now waits on the server
    checks++;
    if (!stalled_ticket || deferral_reported[stalled_ticket % 4096]) {
        failures++;
        printf("FAIL %s: the exchange was not waiting on the server when it was aborted\n", label);
    }
    clock_gettime(CLOCK_MONOTONIC, &start);
    target_abort(target);
    snprintf(what, sizeof(what), "%s: abort", label);
    expect_within(what, since_ms(start), 20);

    quiet_begin();
    run_command(target, &good_command, &reply, &status);
    quiet_end();
    snprintf(what, sizeof(what), "%s: the next exchange after the abort", label);
    expect_within(what, since_ms(start), 600);
    expect_bytes(what, "reply", reply, (const uint8_t *)"OK", 2);
    checks++;
    if (stalled_ticket && deferral_reported[stalled_ticket % 4096]) {
        failures++;
        printf("FAIL %s: the aborted exchange reported a result\n", label);
    }
    good.completed();
}

// An abort that lands after the worker has finished, before the UCI Server sends the
// reply, is the one that must free the job: the worker has already let go of it. LeakSanitizer
// reports the job, its request and its exchange when the abort does not.
static void test_abort_after_done(HttpTarget *target)
{
    ResponsePeer good("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK");
    run_expect_empty(target, "reset late abort fixture", &c_cmd_free_all, status_ok);
    uint8_t header = create_header(target, good.port());
    checks++;
    if (!good.port() || header == 0xFF) {
        failures++;
        printf("FAIL late abort: fixture setup\n");
        return;
    }
    uint8_t exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, header, 0xFF };
    Message command = make_msg(exchange, sizeof(exchange));
    Message *reply, *status;
    deferral_requested = false;
    quiet_begin();
    target->parse_command(&command, &reply, &status);
    quiet_end();
    checks++;
    if (!deferral_requested || !deferral_done(deferral_ticket, 10000)) {
        failures++;
        printf("FAIL late abort: the worker did not finish the exchange\n");
        return;
    }
    target_abort(target); // the reply has not been sent
    good.completed();
    run_expect_empty(target, "release late abort fixture", &c_cmd_free_all, status_ok);
}

static void test_abort_stalled_response(HttpTarget *target)
{
    SilentPeer silent;
    run_expect_empty(target, "reset stall fixture", &c_cmd_free_all, status_ok);
    abort_stalled_exchange(target, "stalled response", create_header(target, silent.port()), 0xFF);
    run_expect_empty(target, "release stall fixture", &c_cmd_free_all, status_ok);
}

static void test_abort_stalled_request(HttpTarget *target)
{
    SlowReader reader(0, -1); // takes the connection and never reads
    run_expect_empty(target, "reset send fixture", &c_cmd_free_all, status_ok);
    uint8_t header = create_header(target, reader.port());
    // A 4 MB body, far more than the two socket buffers hold.
    uint8_t create[] = { 6, HTTP_CMD_BODY_CREATE, HTTP_TYPE_BINARY };
    const uint8_t handle[] = { 0 };
    Message command = make_msg(create, sizeof(create));
    run_expect(target, "create a large body", &command, handle, 1, status_ok);
    uint8_t add[3 + 800] = { 6, HTTP_CMD_BODY_ADD_BINARY, 0 };
    memset(add + 3, 'b', 800);
    command = make_msg(add, sizeof(add));
    Message *reply, *status;
    for (int i = 0; i < 4 * 1024 * 1024 / 800; i++) {
        target->parse_command(&command, &reply, &status);
    }
    abort_stalled_exchange(target, "stalled request", header, 0);
    run_expect_empty(target, "release send fixture", &c_cmd_free_all, status_ok);
}

// A server that answers in pieces with pauses, for longer than HTTP_REQUEST_TIMEOUT_MS
// in all. Only a pause that long fails an exchange, not a slow one that moves.
static void test_trickle(HttpTarget *target)
{
    const char response[] = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n0123456789";
    int pieces = (HTTP_REQUEST_TIMEOUT_MS * 3 / 2) / 250 + 1;
    int piece = (int)(sizeof(response) - 1) / pieces + 1;
    ResponsePeer trickle(response, -1, piece, 250000);
    run_expect_empty(target, "reset trickle fixture", &c_cmd_free_all, status_ok);
    uint8_t header = create_header(target, trickle.port());
    uint8_t exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, header, 0xFF };
    Message command = make_msg(exchange, sizeof(exchange));
    Message *reply, *status;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    quiet_begin();
    run_command(target, &command, &reply, &status);
    quiet_end();
    long ms = since_ms(start);
    expect_bytes("trickle", "reply", reply, (const uint8_t *)"0123456789", 10);
    checks++;
    if (ms < HTTP_REQUEST_TIMEOUT_MS) {
        failures++;
        printf("FAIL trickle: the server took only %d ms, the case needs more than %d\n", (int)ms, HTTP_REQUEST_TIMEOUT_MS);
    }
    checks++;
    if (!trickle.completed()) {
        failures++;
        printf("FAIL trickle: the server did not finish\n");
    }
    run_expect_empty(target, "release trickle fixture", &c_cmd_free_all, status_ok);
}


// A server that keeps sending, slowly but never pausing for a slice, after the abort.
// The worker must see the cancel between reads, not only on a timeout.
static char stream_response[4096];
static int stream_length(void)
{
    int h = snprintf(stream_response, sizeof(stream_response), "HTTP/1.1 200 OK\r\nContent-Length: 100000\r\n\r\n");
    memset(stream_response + h, 'x', 3000);
    return h + 3000;
}

static void test_abort_streaming_response(HttpTarget *target)
{
    ResponsePeer stream(stream_response, stream_length(), 10, 25000); // 10 bytes every 25 ms, ~7.5 s
    run_expect_empty(target, "reset stream fixture", &c_cmd_free_all, status_ok);
    abort_stalled_exchange(target, "streaming response", create_header(target, stream.port()), 0xFF);
    run_expect_empty(target, "release stream fixture", &c_cmd_free_all, status_ok);
}

// More aborted streams than the queue holds, then a C64 reset: the target must work again
// at once, not answer 503 until the streams end.
static void test_aborted_streams_then_reset(HttpTarget *target)
{
    run_expect_empty(target, "reset streams fixture", &c_cmd_free_all, status_ok);
    for (int i = 0; i < HTTP_JOB_QUEUE_DEPTH + 2; i++) {
        ResponsePeer stream(stream_response, stream_length(), 10, 25000);
        uint8_t header = create_header(target, stream.port());
        uint8_t exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, header, 0xFF };
        Message command = make_msg(exchange, sizeof(exchange));
        Message *reply, *status;
        quiet_begin();
        in_target = true;
        target->parse_command(&command, &reply, &status);
        in_target = false;
        quiet_end();
        usleep(100000);
        target_abort(target);
    }
    target_reset(target);
    ResponsePeer good("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK");
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    uint8_t header = create_header(target, good.port());
    uint8_t exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, header, 0xFF };
    Message command = make_msg(exchange, sizeof(exchange));
    Message *reply, *status;
    quiet_begin();
    run_command(target, &command, &reply, &status);
    quiet_end();
    expect_within("aborted streams, reset: the next exchange", since_ms(start), 600);
    expect_bytes("aborted streams, reset", "reply", reply, (const uint8_t *)"OK", 2);
    good.completed();
    run_expect_empty(target, "release streams fixture", &c_cmd_free_all, status_ok);
}

// A connect that cannot complete: the listener's accept queue is full, so the SYN is
// dropped and the connect waits. The abort must reach it within a slice.
static void test_abort_stalled_connect(HttpTarget *target)
{
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(a);
    bind(listener, (struct sockaddr *)&a, len);
    getsockname(listener, (struct sockaddr *)&a, &len);
    listen(listener, 0);
    int fill[3];
    for (int i = 0; i < 3; i++) {
        fill[i] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        connect(fill[i], (struct sockaddr *)&a, len);
    }
    usleep(50000);
    run_expect_empty(target, "reset connect fixture", &c_cmd_free_all, status_ok);
    abort_stalled_exchange(target, "stalled connect", create_header(target, ntohs(a.sin_port)), 0xFF);
    run_expect_empty(target, "release connect fixture", &c_cmd_free_all, status_ok);
    for (int i = 0; i < 3; i++) {
        close(fill[i]);
    }
    close(listener);
}

// While the worker is stuck in a name lookup: aborted exchanges queue behind it and are
// never started, and with the queue full the next exchange gets 503 at once.
static void test_queue_behind_lookup(HttpTarget *target)
{
    LoopbackEndpoint counted;  // must see no connection from a cancelled queued exchange
    counted.start_listening();
    LoopbackEndpoint refused;  // where the held lookup leads: bound, not listening
    run_expect_empty(target, "reset queue fixture", &c_cmd_free_all, status_ok);
    hold_dns(true);
    uint8_t create[64] = { 6, HTTP_CMD_HEADER_CREATE, 1 };
    int length = snprintf((char *)create + 3, sizeof(create) - 3, "http://held.dns:%u/", refused.port());
    Message command = make_msg(create, length + 3);
    Message *reply, *status;
    quiet_begin();
    run_command(target, &command, &reply, &status);
    quiet_end();
    uint8_t held = reply->message[0];
    uint8_t queued = create_header(target, counted.port());

    uint8_t held_exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, held, 0xFF };
    uint8_t queued_exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, queued, 0xFF };
    Message held_command = make_msg(held_exchange, sizeof(held_exchange));
    Message queued_command = make_msg(queued_exchange, sizeof(queued_exchange));
    quiet_begin();
    in_target = true;
    target->parse_command(&held_command, &reply, &status);
    in_target = false;
    quiet_end();
    for (int i = 0; i < 200 && !dns_waiting; i++) {
        usleep(10000);
    }
    target_abort(target);
    int deferred = 0;
    for (int i = 0; i <= HTTP_JOB_QUEUE_DEPTH; i++) {
        deferral_requested = false;
        quiet_begin();
        in_target = true;
        target->parse_command(&queued_command, &reply, &status);
        in_target = false;
        quiet_end();
        if (deferral_requested) {
            deferred++;
            target_abort(target);
        }
    }
    checks++;
    if (deferred != HTTP_JOB_QUEUE_DEPTH || !status->length ||
        memcmp(status->message, "503 SERVICE UNAVAILABLE", status->length)) {
        failures++;
        printf("FAIL queue behind a lookup: %d exchanges queued, then status %.*s (expected %d, then 503)\n",
               deferred, status->length, status->message, HTTP_JOB_QUEUE_DEPTH);
    }
    hold_dns(false);
    usleep(300000);
    struct pollfd pending = { -1, POLLIN, 0 };
    int listener = -1;
    // LoopbackEndpoint keeps its descriptor private; a connection shows as a readable listener.
    for (int fd = 3; fd < 1024 && listener < 0; fd++) {
        struct sockaddr_in a;
        socklen_t len = sizeof(a);
        int listening = 0;
        socklen_t ll = sizeof(listening);
        if (getsockname(fd, (struct sockaddr *)&a, &len) == 0 && ntohs(a.sin_port) == counted.port() &&
            getsockopt(fd, SOL_SOCKET, SO_ACCEPTCONN, &listening, &ll) == 0 && listening) {
            listener = fd;
        }
    }
    pending.fd = listener;
    checks++;
    if (listener < 0 || poll(&pending, 1, 0) != 0) {
        failures++;
        printf("FAIL queue behind a lookup: a cancelled queued exchange connected\n");
    }
    ResponsePeer good("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK");
    uint8_t header = create_header(target, good.port());
    uint8_t exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, header, 0xFF };
    Message good_command = make_msg(exchange, sizeof(exchange));
    quiet_begin();
    run_command(target, &good_command, &reply, &status);
    quiet_end();
    expect_bytes("queue behind a lookup: afterwards", "reply", reply, (const uint8_t *)"OK", 2);
    good.completed();
    run_expect_empty(target, "release queue fixture", &c_cmd_free_all, status_ok);
}

// A server that reads the request in bites of at most 4 KB, gap_us apart, and answers OK
// once it has the whole body.
static pid_t start_bite_reader(LoopbackEndpoint& endpoint, int gap_us)
{
    endpoint.set_receive_buffer(4096);
    endpoint.start_listening();
    pid_t child = fork();
    if (child == 0) {
        alarm(30);
        int client = endpoint.accept_connection();
        char buf[4096];
        char head[8192];
        int got = 0, body = -1, have = 0;
        while (client >= 0) {
            usleep(gap_us);
            int n = recv(client, buf, sizeof(buf), 0);
            if (n <= 0) {
                _exit(2);
            }
            if (body < 0) {
                int keep = (got + n < (int)sizeof(head) - 1) ? n : (int)sizeof(head) - 1 - got;
                memcpy(head + got, buf, keep);
                got += keep;
                head[got] = 0;
                char *end = strstr(head, "\r\n\r\n");
                char *cl = strstr(head, "Content-Length: ");
                if (end && cl) {
                    body = atoi(cl + 16);
                    have = got - (int)(end + 4 - head);
                }
            } else {
                have += n;
            }
            if (body >= 0 && have >= body) {
                const char ok[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK";
                send(client, ok, sizeof(ok) - 1, 0);
                _exit(0);
            }
        }
        _exit(3);
    }
    return child;
}

// Fills body 0 with a binary body of `bytes`.
static void make_body(HttpTarget *target, int bytes)
{
    uint8_t create[] = { 6, HTTP_CMD_BODY_CREATE, HTTP_TYPE_BINARY };
    const uint8_t handle[] = { 0 };
    Message command = make_msg(create, sizeof(create));
    run_expect(target, "create a binary body", &command, handle, 1, status_ok);
    uint8_t add[3 + 800] = { 6, HTTP_CMD_BODY_ADD_BINARY, 0 };
    memset(add + 3, 't', 800);
    command = make_msg(add, sizeof(add));
    Message *reply, *status;
    for (int i = 0; i < bytes / 800; i++) {
        target->parse_command(&command, &reply, &status);
    }
}

// A server that reads the request in small bites with pauses longer than a slice, for
// longer than HTTP_REQUEST_TIMEOUT_MS in all. Each bite is progress, so it completes.
static void test_trickle_request(HttpTarget *target)
{
    LoopbackEndpoint endpoint;
    pid_t child = start_bite_reader(endpoint, 150000);
    run_expect_empty(target, "reset trickle request fixture", &c_cmd_free_all, status_ok);
    uint8_t header = create_header(target, endpoint.port());
    make_body(target, 96 * 1024);
    uint8_t exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, header, 0 };
    Message command = make_msg(exchange, sizeof(exchange));
    Message *reply, *status;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    small_send_buffer = true;
    quiet_begin();
    run_command(target, &command, &reply, &status);
    quiet_end();
    small_send_buffer = false;
    long ms = since_ms(start);
    expect_bytes("trickle request", "reply", reply, (const uint8_t *)"OK", 2);
    printf("trickle request: %d ms\n", (int)ms);
    checks++;
    if (ms < HTTP_REQUEST_TIMEOUT_MS) {
        failures++;
        printf("FAIL trickle request: the server took only %d ms, the case needs more than %d\n",
               (int)ms, HTTP_REQUEST_TIMEOUT_MS);
    }
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    run_expect_empty(target, "release trickle request fixture", &c_cmd_free_all, status_ok);
}

struct SlowLookupServer {
    int listener;
    pthread_t thread;
};

// Releases the held lookup after longer than HTTP_REQUEST_TIMEOUT_MS, then lets the
// stalled connect through and answers the one connection that sends a request.
static void *slow_lookup_server(void *arg)
{
    SlowLookupServer *server = (SlowLookupServer *)arg;
    usleep((HTTP_REQUEST_TIMEOUT_MS + 500) * 1000);
    hold_dns(false);
    usleep(50000);
    const char response[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK";
    struct pollfd wait_accept = { server->listener, POLLIN, 0 };
    while (poll(&wait_accept, 1, 4000) > 0) {
        int client = accept(server->listener, NULL, NULL);
        if (client < 0) {
            break;
        }
        struct pollfd request = { client, POLLIN, 0 };
        char buffer[1024];
        if (poll(&request, 1, 300) > 0 && recv(client, buffer, sizeof(buffer), 0) > 0) {
            send(client, response, sizeof(response) - 1, MSG_NOSIGNAL);
            usleep(100000);
            close(client);
            break;
        }
        close(client);
    }
    return NULL;
}

// A name lookup that takes longer than HTTP_REQUEST_TIMEOUT_MS is not part of the
// wait: the exchange that follows it, against a server that does answer (its connect
// needs a retransmitted SYN, so it takes more than one slice), must succeed.
static void test_slow_lookup(HttpTarget *target)
{
    SlowLookupServer server;
    server.listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(a);
    bind(server.listener, (struct sockaddr *)&a, len);
    getsockname(server.listener, (struct sockaddr *)&a, &len);
    listen(server.listener, 0);
    int fill[3];
    for (int i = 0; i < 3; i++) {
        fill[i] = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
        connect(fill[i], (struct sockaddr *)&a, len);
    }
    usleep(50000);
    run_expect_empty(target, "reset slow lookup fixture", &c_cmd_free_all, status_ok);
    hold_dns(true);
    uint8_t create[64] = { 6, HTTP_CMD_HEADER_CREATE, 1 };
    int length = snprintf((char *)create + 3, sizeof(create) - 3, "http://held.dns:%u/", ntohs(a.sin_port));
    Message command = make_msg(create, length + 3);
    Message *reply, *status;
    quiet_begin();
    run_command(target, &command, &reply, &status);
    quiet_end();
    uint8_t header = reply->message[0];
    pthread_create(&server.thread, NULL, slow_lookup_server, &server);
    uint8_t exchange[] = { 6, HTTP_CMD_DO_EXCHANGE_RAW, header, 0xFF };
    Message exchange_command = make_msg(exchange, sizeof(exchange));
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    quiet_begin();
    run_command(target, &exchange_command, &reply, &status);
    quiet_end();
    long ms = since_ms(start);
    pthread_join(server.thread, NULL);
    expect_bytes("slow lookup", "reply", reply, (const uint8_t *)"OK", 2);
    checks++;
    if (ms < HTTP_REQUEST_TIMEOUT_MS) {
        failures++;
        printf("FAIL slow lookup: took only %d ms, the case needs more than %d\n", (int)ms, HTTP_REQUEST_TIMEOUT_MS);
    }
    run_expect_empty(target, "release slow lookup fixture", &c_cmd_free_all, status_ok);
    for (int i = 0; i < 3; i++) {
        close(fill[i]);
    }
    close(server.listener);
}

// A server that keeps reading the request, never pausing for a slice, when the C64
// aborts: the worker must see the cancel between chunks, not only on a timeout.
static void test_abort_reading_server(HttpTarget *target)
{
    LoopbackEndpoint endpoint;
    pid_t child = start_bite_reader(endpoint, 20000);
    run_expect_empty(target, "reset reading-server fixture", &c_cmd_free_all, status_ok);
    uint8_t header = create_header(target, endpoint.port());
    make_body(target, 1024 * 1024);
    small_send_buffer = true;
    abort_stalled_exchange(target, "server still reading the request", header, 0);
    small_send_buffer = false;
    kill(child, SIGKILL);
    waitpid(child, NULL, 0);
    run_expect_empty(target, "release reading-server fixture", &c_cmd_free_all, status_ok);
}

// Replies that end with their headers: the reply to HEAD, and a 204 or 304 reply,
// whatever Content-Length they announce (RFC 9110 section 6.4.1). The exchange is
// complete when the headers end, and does not wait for a body that never comes.
static void test_bodyless_responses(HttpTarget *target)
{
    struct Case {
        const char *name;
        uint8_t verb;
        const char *response;
        int hold_ms; // the server keeps the connection open this long
        const char *body; // what the C64 must get as the reply (raw exchange only); NULL: nothing
        bool fail; // the exchange must end in 503 SERVICE UNAVAILABLE, with no reply
    };
    static const Case cases[] = {
        { "HEAD with Content-Length", 6, "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n", 0, NULL },
        { "HEAD with chunked encoding", 6, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", 0, NULL },
        { "HEAD, connection kept open", 6, "HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n", 4000, NULL },
        { "HEAD without framing", 6, "HTTP/1.1 200 OK\r\n\r\n", 0, NULL },
        { "HEAD without framing, connection kept open", 6, "HTTP/1.1 200 OK\r\n\r\n", 4000, NULL },
        { "304 with Content-Length", 1, "HTTP/1.1 304 Not Modified\r\nContent-Length: 100\r\n\r\n", 0, NULL },
        { "304, connection kept open", 1, "HTTP/1.1 304 Not Modified\r\nContent-Length: 100\r\n\r\n", 4000, NULL },
        { "204 without framing", 1, "HTTP/1.1 204 No Content\r\n\r\n", 0, NULL },
        // A status line without a status code is not a reply: the parser rejects it.
        { "no status code, Content-Length 0", 1, "HTTP/1.1\r\nContent-Length: 0\r\n\r\n", 0, NULL, true },
        { "no status code, Content-Length body", 1, "HTTP/1.1\r\nContent-Length: 5\r\n\r\nhello", 0, NULL, true },
        // No length and no chunking: the body runs until the server closes.
        { "no framing, ended by close", 1, "HTTP/1.1 200 OK\r\n\r\nhello", 0, "hello" },
        // A chunk size that is not hexadecimal is a broken reply, not an empty one.
        { "bad chunk size", 1, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\nhello\r\n0\r\n\r\n", 0, NULL, true },
    };
    int baseline = open_descriptor_count();
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (int raw = 0; raw <= 1; ++raw) {
            const Case& c = cases[i];
            char label[96];
            snprintf(label, sizeof(label), "bodyless: %s, %s", c.name, raw ? "raw" : "object");
            {
                ResponsePeer peer(c.response, -1, 0, 0, c.hold_ms);
                checks++;
                if (!peer.port()) {
                    failures++;
                    printf("FAIL response peer setup\n");
                    return;
                }
                run_expect_empty(target, "reset bodyless fixture", &c_cmd_free_all, status_ok);
                uint8_t create[128] = { 6, HTTP_CMD_HEADER_CREATE, c.verb };
                int length = snprintf((char *)create + 3, sizeof(create) - 3,
                                      "http://127.0.0.1:%u/", peer.port());
                Message command = make_msg(create, length + 3);
                const uint8_t handle[] = { 0 };
                run_expect(target, "create bodyless header", &command, handle, 1, status_ok);
                Message *reply, *status;
                struct timespec start;
                clock_gettime(CLOCK_MONOTONIC, &start);
                quiet_begin();
                run_command(target, raw ? &c_exchange_raw : &c_exchange, &reply, &status);
                quiet_end();
                long ms = elapsed_ms(start);
                // Well inside the stall limit: nothing was waited out.
                checks++;
                if (ms > 2000) {
                    failures++;
                    printf("FAIL %s: took %d ms\n", label, (int)ms);
                }
                if (raw && c.body) {
                    expect_bytes(label, "reply", reply, (const uint8_t *)c.body, strlen(c.body));
                } else {
                    expect_empty(label, "reply", reply);
                }
                if (c.fail) {
                    expect_text(label, "status", status, "503 SERVICE UNAVAILABLE");
                } else if (raw) {
                    // The status channel carries the header block only.
                    const char *end = strstr(c.response, "\r\n\r\n") + 4;
                    expect_bytes(label, "status", status, (const uint8_t *)c.response, end - c.response);
                } else {
                    // There is no JSON in an empty body, as for Content-Length: 0.
                    expect_text(label, "status", status, "400 NO VALID JSON");
                }
                expect_last(label, reply, true);
                if (!c.hold_ms && !c.fail) {
                    checks++;
                    if (!peer.completed()) {
                        failures++;
                        printf("FAIL %s: peer did not finish\n", label);
                    }
                }
                run_expect_empty(target, "release bodyless fixture", &c_cmd_free_all, status_ok);
            }
            expect_descriptor_count("bodyless response releases sockets", baseline);
        }
    }
}

// A command that ends before the bytes its format requires. The C64 writes the command into
// a buffer that is not cleared, so what follows it there is left over from earlier commands.
struct ShortCommand {
    const char *name;
    const char *bytes;        // the command at its shortest valid length
    int length;               // that length
    const char *status;       // status at that length
};

static const ShortCommand short_commands[] = {
    { "identify",      "\x06\x01",                   2, status_ok },
    { "free all",      "\x06\x10",                   2, status_ok },
    { "header create", "\x06\x11\x01""host",         7, status_ok },
    { "header free",   "\x06\x12\x00",               3, status_ok },
    { "header add",    "\x06\x13\x00""b: c",         7, status_ok },
    { "header query",  "\x06\x14\x00""a",            4, status_ok },
    { "header list",   "\x06\x15\x00\x00",           4, status_ok },
    { "body create",   "\x06\x21\x02",               3, status_ok },
    { "body free",     "\x06\x22\x00",               3, status_ok },
    { "add int",       "\x06\x23\x00\x01""k\x05",    6, status_ok },
    { "add bool",      "\x06\x24\x00\x01""k\x01",    6, status_ok },
    { "add string",    "\x06\x25\x00\x01""k\x02""vw", 8, status_ok },
    { "add object",    "\x06\x26\x00\x01""k",        5, status_ok },
    { "add array",     "\x06\x27\x00\x01""k",        5, status_ok },
    { "body up",       "\x06\x28\x00",               3, status_ok },
    { "body remove",   "\x06\x29\x00",               3, status_ok },
    { "body query",    "\x06\x2A\x00",               3, status_ok },
    { "body move",     "\x06\x2B\x00",               3, status_ok },
    { "add binary",    "\x06\x2C\x01",               3, status_ok },
    // Four bytes reach the decoder, but no value is that short.
    { "body add",      "\x06\x2D\x02\x02\x01",       5, status_ok },
    { "body clear",    "\x06\x2E\x00",               3, status_ok },
    // Nothing listens on port 1, so an exchange that is accepted ends in 503.
    { "exchange",      "\x06\x31\x00\xFF",           4, "503 SERVICE UNAVAILABLE" },
    { "exchange raw",  "\x06\x32\x00\xFF",           4, "503 SERVICE UNAVAILABLE" },
};

static void send_bytes(HttpTarget *target, const char *bytes, int length, Message **reply, Message **status)
{
    static uint8_t buffer[CMD_MAX_COMMAND_LEN];
    memcpy(buffer, bytes, length);
    Message command = make_msg(buffer, length);
    quiet_begin();
    run_command(target, &command, reply, status);
    quiet_end();
}

// Header 0; body 0 an object with the editing position one level down; body 1 binary;
// body 2 an array.
static void short_command_fixture(HttpTarget *target)
{
    static const struct { const char *bytes; int length; } setup[] = {
        { "\x06\x11\x01""127.0.0.1:1", 14 },
        { "\x06\x13\x00""a: b", 7 },
        { "\x06\x21\x02", 3 },
        { "\x06\x26\x00\x01""o", 5 },
        { "\x06\x23\x00\x01""x\x01", 6 },
        { "\x06\x21\x01", 3 },
        { "\x06\x21\x03", 3 },
    };
    Message *reply;
    Message *status;

    for (unsigned i = 0; i < sizeof(setup) / sizeof(setup[0]); i++) {
        send_bytes(target, setup[i].bytes, setup[i].length, &reply, &status);
    }
}

// Everything a command could have changed that the target can report: header 0, and body 0
// after one more value is added at the editing position.
static int short_command_state(HttpTarget *target, uint8_t *state)
{
    static const struct { const char *bytes; int length; } probes[] = {
        { "\x06\x15\x00\x00", 4 },
        { "\x06\x23\x00\x01""m\x07", 6 },
        { "\x06\x2A\x00", 3 },
    };
    Message *reply;
    Message *status;
    int used = 0;

    for (unsigned i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        send_bytes(target, probes[i].bytes, probes[i].length, &reply, &status);
        memcpy(state + used, status->message, status->length);
        used += status->length;
        memcpy(state + used, reply->message, reply->length);
        used += reply->length;
    }
    return used;
}

// Runs one case in a child, so that a memory error fails that case only.
// stale: the rest of the shortest valid command follows in the buffer, as left over bytes
// would. Otherwise the buffer ends with the command, so that a read behind it is caught.
static void run_short_command(HttpTarget *target, const ShortCommand& c, int length, bool stale,
                              const char *expected_status, bool unchanged)
{
    checks++;
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        alarm(10);
        failures = 0;
        uint8_t before[2 * CMD_MAX_REPLY_LEN];
        uint8_t after[2 * CMD_MAX_REPLY_LEN];
        short_command_fixture(target);
        int before_len = unchanged ? short_command_state(target, before) : 0;
        if (unchanged) {
            // The probe added a value, so start again from the fixture.
            Message *reply;
            Message *status;
            send_bytes(target, "\x06\x10", 2, &reply, &status);
            short_command_fixture(target);
        }

        uint8_t *buffer = new uint8_t[stale ? c.length : length];
        memcpy(buffer, c.bytes, stale ? c.length : length);
        Message command = make_msg(buffer, length);
        Message *reply;
        Message *status;
        quiet_begin();
        run_command(target, &command, &reply, &status);
        quiet_end();
        expect_text(c.name, "status", status, expected_status);
        if (unchanged) {
            expect_empty(c.name, "reply", reply);
            int after_len = short_command_state(target, after);
            checks++;
            if (!same_bytes(before, before_len, after, after_len)) {
                failures++;
                printf("FAIL %s changed the headers or a body\n", c.name);
            }
        }
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }
    int result = 0;
    if (pid < 0 || waitpid(pid, &result, 0) != pid || !WIFEXITED(result) || WEXITSTATUS(result)) {
        failures++;
        printf("FAIL %s, length %d, %s buffer\n", c.name, length, stale ? "stale" : "exact");
    }
}

static void test_short_commands(HttpTarget *target)
{
    for (unsigned i = 0; i < sizeof(short_commands) / sizeof(short_commands[0]); i++) {
        const ShortCommand& c = short_commands[i];
        // "body add" at four bytes is refused by its decoder, with a text of its own.
        int refused_below = (c.bytes[1] == HTTP_CMD_BODY_ADD) ? c.length - 1 : c.length;
        for (int length = 1; length < refused_below; length++) {
            run_short_command(target, c, length, true, status_bad_cmd, true);
            run_short_command(target, c, length, false, status_bad_cmd, true);
        }
        run_short_command(target, c, c.length, false, c.status, false);
    }
}

// BODY_REMOVE, BODY_QUERY and BODY_MOVE take a path, which the status of a failed look up
// quotes. The status holds 255 characters; a command holds a path of up to 892 bytes.
#define MAX_PATH_BYTES (CMD_MAX_COMMAND_LEN - 1 - 3)

// Body 0: { "a" : 1, "l" : [ 10, 20, 30 ] }
static void path_fixture(HttpTarget *target)
{
    static const struct { const char *bytes; int length; } setup[] = {
        { "\x06\x21\x02", 3 },
        { "\x06\x23\x00\x01""a\x01", 6 },
        { "\x06\x27\x00\x01""l", 5 },
        { "\x06\x23\x00\x00\x0A", 5 },
        { "\x06\x23\x00\x00\x14", 5 },
        { "\x06\x23\x00\x00\x1E", 5 },
        { "\x06\x28\x00", 3 },
    };
    Message *reply;
    Message *status;

    for (unsigned i = 0; i < sizeof(setup) / sizeof(setup[0]); i++) {
        send_bytes(target, setup[i].bytes, setup[i].length, &reply, &status);
    }
}

static int path_state(HttpTarget *target, uint8_t *state)
{
    Message *reply;
    Message *status;

    send_bytes(target, "\x06\x2A\x00", 3, &reply, &status);
    memcpy(state, reply->message, reply->length);
    return reply->length;
}

// Runs one path command in a child, so that a memory error fails that case only. A path
// that is refused must leave the body as it was.
static void run_path_case(HttpTarget *target, const char *name, uint8_t cmd, const char *path,
                          const char *expected_status)
{
    int path_length = strlen(path);
    checks++;
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        alarm(10);
        failures = 0;
        uint8_t before[CMD_MAX_REPLY_LEN];
        uint8_t after[CMD_MAX_REPLY_LEN];
        path_fixture(target);
        int before_len = path_state(target, before);

        uint8_t *buffer = new uint8_t[3 + path_length];
        buffer[0] = 0x06;
        buffer[1] = cmd;
        buffer[2] = 0x00;
        memcpy(buffer + 3, path, path_length);
        Message command = make_msg(buffer, 3 + path_length);
        Message *reply;
        Message *status;
        quiet_begin();
        run_command(target, &command, &reply, &status);
        quiet_end();
        expect_text(name, "status", status, expected_status);
        if (strcmp(expected_status, status_ok) != 0) {
            expect_empty(name, "reply", reply);
            int after_len = path_state(target, after);
            checks++;
            if (!same_bytes(before, before_len, after, after_len)) {
                failures++;
                printf("FAIL %s changed the body\n", name);
            }
        } else if (cmd == HTTP_CMD_BODY_QUERY) {
            static const uint8_t twenty[] = { HTTP_DATA_INTEGER, 20, 0, 0, 0 };
            expect_bytes(name, "reply", reply, twenty, sizeof(twenty));
        }
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }
    int result = 0;
    if (pid < 0 || waitpid(pid, &result, 0) != pid || !WIFEXITED(result) || WEXITSTATUS(result)) {
        failures++;
        printf("FAIL %s, command %02x, path of %d bytes\n", name, cmd, path_length);
    }
}

static void test_path_limits(HttpTarget *target)
{
    static const uint8_t commands[] = { HTTP_CMD_BODY_REMOVE, HTTP_CMD_BODY_QUERY, HTTP_CMD_BODY_MOVE };

    // A look up that fails at a name of 'x' characters, once for each status that quotes it.
    static const struct {
        const char *name;
        const char *before, *after;               // the path around the name
        const char *status_before, *status_after; // the status around the name
    } quoted[] = {
        { "missing entry",    "",   "%0", "400 BAD FORMAT: ENTRY ",   " NOT FOUND" },
        { "missing element",  "",   "",   "400 BAD FORMAT: ELEMENT ", " NOT FOUND" },
        { "index on a value", "a/", "%0", "400 BAD FORMAT: ELEMENT IS NOT AN OBJECT (", ")" },
        { "name on a value",  "a/", "",   "400 BAD FORMAT: ELEMENT IS NOT AN OBJECT (", ")" },
    };
    // Indexes, as digits. An int holds at most 2147483647.
    static char many_digits[801];
    memset(many_digits, '1', sizeof(many_digits) - 1);
    static const struct { const char *digits; const char *status; } indexes[] = {
        { "000000000000001", status_ok },
        { "999999999",   "400 BAD FORMAT: INDEX 999999999 OUT OF BOUNDS" },
        { "2147483647",  "400 BAD FORMAT: INDEX 2147483647 OUT OF BOUNDS" },
        { "2147483648",  "400 BAD FORMAT: INDEX 2147483647 OUT OF BOUNDS" },
        { "4294967296",  "400 BAD FORMAT: INDEX 2147483647 OUT OF BOUNDS" },
        { "4294967297",  "400 BAD FORMAT: INDEX 2147483647 OUT OF BOUNDS" },
        { "99999999999", "400 BAD FORMAT: INDEX 2147483647 OUT OF BOUNDS" },
        { many_digits,   "400 BAD FORMAT: INDEX 2147483647 OUT OF BOUNDS" },
    };
    char path[MAX_PATH_BYTES + 1];
    char name[MAX_PATH_BYTES + 1];
    char text[2 * CMD_MAX_COMMAND_LEN];

    for (unsigned c = 0; c < sizeof(commands); c++) {
        for (unsigned q = 0; q < sizeof(quoted) / sizeof(quoted[0]); q++) {
            // The longest name whose status is not cut, one less, one more, and the
            // longest that a command can carry.
            int fits = HTTP_MAX_STATUS_BYTES - strlen(quoted[q].status_before) - strlen(quoted[q].status_after);
            int longest = MAX_PATH_BYTES - strlen(quoted[q].before) - strlen(quoted[q].after);
            const int lengths[] = { fits - 1, fits, fits + 1, longest };
            for (unsigned l = 0; l < sizeof(lengths) / sizeof(lengths[0]); l++) {
                memset(name, 'x', lengths[l]);
                name[lengths[l]] = 0;
                snprintf(path, sizeof(path), "%s%s%s", quoted[q].before, name, quoted[q].after);
                snprintf(text, sizeof(text), "%s%s%s", quoted[q].status_before, name, quoted[q].status_after);
                text[HTTP_MAX_STATUS_BYTES] = 0;
                run_path_case(target, quoted[q].name, commands[c], path, text);
            }
        }
        for (unsigned i = 0; i < sizeof(indexes) / sizeof(indexes[0]); i++) {
            snprintf(path, sizeof(path), "l%s%s", "%", indexes[i].digits);
            run_path_case(target, "index after %", commands[c], path, indexes[i].status);
            snprintf(path, sizeof(path), "l[%s]", indexes[i].digits);
            run_path_case(target, "index in brackets", commands[c], path, indexes[i].status);
        }
        run_path_case(target, "index on an integer", commands[c], "a%4294967296",
                      "400 BAD FORMAT: ELEMENT IS NOT INDEXABLE (2147483647)");
    }
}

// Lists and objects may be nested this deep, counted from the root of a body. The UCI task
// has a small stack, and reading, rendering and deleting a body recurse once per level.
#define NESTING_LIMIT 31
static const char status_too_deep[] = "400 BAD FORMAT: NESTING TOO DEEP";

// The number of nested lists and objects in a BODY_QUERY reply, from `p`.
static int reply_depth(const uint8_t *&p, const uint8_t *end)
{
    if (p >= end) {
        return -1000;
    }
    uint8_t type = *p++;
    if (type == HTTP_DATA_INTEGER) {
        p += 4;
        return 0;
    }
    if (type == HTTP_DATA_BOOL) {
        p += 1;
        return 0;
    }
    if (type == HTTP_DATA_STRING) {
        p += 1 + *p;
        return 0;
    }
    int entries = *p++;
    int deepest = 0;
    for (int i = 0; i < entries; i++) {
        if (type == HTTP_DATA_OBJECT) {
            p += 1 + *p;
        }
        int depth = reply_depth(p, end);
        deepest = (depth > deepest) ? depth : deepest;
    }
    return deepest + 1;
}

static void expect_depth(HttpTarget *target, const char *label, uint8_t handle, int expected)
{
    const char query[] = { 0x06, HTTP_CMD_BODY_QUERY, (char)handle };
    Message *reply;
    Message *status;

    send_bytes(target, query, sizeof(query), &reply, &status);
    const uint8_t *p = reply->message;
    int depth = reply_depth(p, reply->message + reply->length);
    checks++;
    if (depth != expected) {
        failures++;
        printf("FAIL %s: body is %d deep, expected %d\n", label, depth, expected);
    }
}

static void expect_command(HttpTarget *target, const char *label, const char *bytes, int length,
                           const char *expected_status)
{
    Message *reply;
    Message *status;

    send_bytes(target, bytes, length, &reply, &status);
    expect_text(label, "status", status, expected_status);
}

static void new_body(HttpTarget *target, uint8_t format)
{
    const char create[] = { 0x06, HTTP_CMD_BODY_CREATE, (char)format };
    Message *reply;
    Message *status;

    send_bytes(target, "\x06\x10", 2, &reply, &status);
    send_bytes(target, create, sizeof(create), &reply, &status);
}

// Appends an encoded value of `levels` nested lists or objects, the innermost one empty.
static int put_nested(uint8_t *out, uint8_t type, int levels)
{
    int used = 0;
    for (int i = 0; i < levels; i++) {
        out[used++] = type;
        out[used++] = (i == levels - 1) ? 0 : 1;
        if ((type == HTTP_DATA_OBJECT) && (i < levels - 1)) {
            out[used++] = 1;
            out[used++] = 'k';
        }
    }
    return used;
}

// BODY_ADD of one such value to body 0, in an object (with a key) or in a list.
static void add_nested(HttpTarget *target, const char *label, bool keyed, uint8_t type, int levels,
                       const char *expected_status)
{
    uint8_t command[CMD_MAX_COMMAND_LEN] = { 0x06, HTTP_CMD_BODY_ADD, 0x00 };
    int used = 3;

    if (keyed) {
        command[used++] = 1;
        command[used++] = 'n';
    }
    used += put_nested(command + used, type, levels);
    expect_command(target, label, (const char *)command, used, expected_status);
}

static void test_nesting_encoded(HttpTarget *target)
{
    static const uint8_t types[] = { HTTP_DATA_ARRAY, HTTP_DATA_OBJECT };
    static const int levels[] = { 1, NESTING_LIMIT - 2, NESTING_LIMIT - 1, NESTING_LIMIT,
                                  NESTING_LIMIT + 1, 100, 200 };

    for (unsigned t = 0; t < sizeof(types); t++) {
        for (unsigned i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
            for (int list = 0; list <= 1; list++) {
                // The root is one level.
                bool fits = 1 + levels[i] <= NESTING_LIMIT;
                new_body(target, list ? HTTP_TYPE_JSON_ARRAY : HTTP_TYPE_JSON_OBJ);
                add_nested(target, "add a nested value", !list, types[t], levels[i],
                           fits ? status_ok : status_too_deep);
                expect_depth(target, "add a nested value", 0, fits ? 1 + levels[i] : 1);
            }
        }
    }

    // A refused command adds none of its values.
    new_body(target, HTTP_TYPE_JSON_ARRAY);
    uint8_t command[CMD_MAX_COMMAND_LEN] = { 0x06, HTTP_CMD_BODY_ADD, 0x00, HTTP_DATA_ARRAY, 0 };
    int used = 5 + put_nested(command + 5, HTTP_DATA_ARRAY, NESTING_LIMIT);
    expect_command(target, "a value after a good one", (const char *)command, used, status_too_deep);
    expect_depth(target, "a value after a good one", 0, 1);
}

static void test_nesting_commands(HttpTarget *target)
{
    static const char add_array[] = "\x06\x27\x00\x01""a";
    static const char add_object[] = "\x06\x26\x00\x01""o";
    static const char add_int[] = "\x06\x23\x00\x01""i\x05";
    static const char up[] = "\x06\x28\x00";

    for (int object = 0; object <= 1; object++) {
        const char *add = object ? add_object : add_array;

        new_body(target, HTTP_TYPE_JSON_OBJ);
        for (int depth = 2; depth <= NESTING_LIMIT; depth++) {
            expect_command(target, "add a level", add, 5, status_ok);
        }
        expect_depth(target, "add up to the limit", 0, NESTING_LIMIT);
        expect_command(target, "add a list at the limit", add_array, 5, status_too_deep);
        expect_command(target, "add an object at the limit", add_object, 5, status_too_deep);
        for (int i = 0; i < 100; i++) {
            Message *reply;
            Message *status;
            send_bytes(target, add, 5, &reply, &status);
        }
        expect_depth(target, "add beyond the limit", 0, NESTING_LIMIT);
        add_nested(target, "encoded list at the limit", object, HTTP_DATA_ARRAY, 1, status_too_deep);
        expect_command(target, "add a value at the limit", add_int, 6, status_ok);
        expect_command(target, "up from the limit", up, 3, status_ok);
        expect_command(target, "add a level again", add, 5, status_ok);
    }

    // An encoded value counts the levels above the editing position.
    const int above = 20;
    for (int extra = 0; extra <= 1; extra++) {
        new_body(target, HTTP_TYPE_JSON_ARRAY);
        for (int depth = 2; depth <= above; depth++) {
            expect_command(target, "go down", add_array, 5, status_ok);
        }
        add_nested(target, "encoded below the editing position", false, HTTP_DATA_ARRAY,
                   NESTING_LIMIT - above + extra, extra ? status_too_deep : status_ok);
        expect_depth(target, "encoded below the editing position", 0, extra ? above : NESTING_LIMIT);
    }
}

// `levels` nested lists or objects as text.
static int nested_text(char *text, bool object, int levels)
{
    char *p = text;
    for (int i = 0; i < levels; i++) {
        p += sprintf(p, object ? (i == levels - 1 ? "{" : "{\"k\":") : "[");
    }
    for (int i = 0; i < levels; i++) {
        *p++ = object ? '}' : ']';
    }
    *p = 0;
    return p - text;
}

// The JSON of a server, as the parser reads it for a reply and for create_body_from_json.
static void test_nesting_parser(HttpTarget *target)
{
    static const int levels[] = { NESTING_LIMIT - 1, NESTING_LIMIT, NESTING_LIMIT + 1, 100, 990 };
    static char text[8192];

    for (int object = 0; object <= 1; object++) {
        for (unsigned i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
            Message *reply;
            Message *status;
            send_bytes(target, "\x06\x10", 2, &reply, &status);
            int size = nested_text(text, object, levels[i]);
            uint8_t handle = 0xFF;
            quiet_begin();
            int tokens = target->create_body_from_json(text, size, &handle);
            quiet_end();
            checks++;
            if ((tokens > 0) != (levels[i] <= NESTING_LIMIT)) {
                failures++;
                printf("FAIL parse %d nested %s: %d\n", levels[i], object ? "objects" : "lists", tokens);
            }
        }
    }
}

static void test_nesting_reply(HttpTarget *target)
{
    for (int levels = NESTING_LIMIT; levels <= NESTING_LIMIT + 1; levels++) {
        char text[256], response[512];
        int size = nested_text(text, false, levels);
        snprintf(response, sizeof(response), "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%s", size, text);

        ResponsePeer peer(response);
        checks++;
        if (!peer.port()) {
            failures++;
            printf("FAIL nesting peer setup\n");
            return;
        }
        run_expect_empty(target, "reset nesting fixture", &c_cmd_free_all, status_ok);
        uint8_t create[128] = { 6, HTTP_CMD_HEADER_CREATE, 1 };
        int length = snprintf((char *)create + 3, sizeof(create) - 3, "http://127.0.0.1:%u/", peer.port());
        Message command = make_msg(create, length + 3);
        const uint8_t handle[] = { 0 };
        run_expect(target, "create nesting header", &command, handle, 1, status_ok);
        Message *reply;
        Message *status;
        quiet_begin();
        run_command(target, &c_exchange, &reply, &status);
        quiet_end();
        if (levels <= NESTING_LIMIT) {
            const uint8_t handles[] = { 1, 0 };
            expect_bytes("reply at the limit", "handles", reply, handles, sizeof(handles));
            expect_text("reply at the limit", "status", status, "200 OK");
        } else {
            expect_empty("reply beyond the limit", "reply", reply);
            expect_text("reply beyond the limit", "status", status, "400 NO VALID JSON");
        }
        checks++;
        if (!peer.completed()) {
            failures++;
            printf("FAIL nesting peer did not finish\n");
        }
        run_expect_empty(target, "release nesting fixture", &c_cmd_free_all, status_ok);
    }
}

// A list of strings whose BODY_QUERY reply is `total` bytes long. Writes that reply.
static void long_list(HttpTarget *target, int total, uint8_t *expected)
{
    int used = 0;
    int items = 0;

    new_body(target, HTTP_TYPE_JSON_ARRAY);
    expected[used++] = HTTP_DATA_ARRAY;
    used++; // the number of items
    while (used < total) {
        int rest = total - used;
        int length = (rest > 204) ? 200 : (rest > 202) ? 100 : rest - 2;
        uint8_t command[5 + 200] = { 0x06, HTTP_CMD_BODY_ADD_STRING, 0x00, 0x00, (uint8_t)length };
        expected[used++] = HTTP_DATA_STRING;
        expected[used++] = (uint8_t)length;
        for (int i = 0; i < length; i++) {
            command[5 + i] = expected[used++] = 'a' + (items + i) % 26;
        }
        Message *reply;
        Message *status;
        send_bytes(target, (const char *)command, 5 + length, &reply, &status);
        items++;
    }
    expected[1] = (uint8_t)items;
}

// A reply that does not fit in one part: every part but the last one is full, and together
// they are the whole reply.
static void test_query_continuation(HttpTarget *target)
{
    static const int totals[] = { 100, 894, 895, 896, 897, 1000, 1789, 1790, 1791, 2000, 5000 };
    static uint8_t expected[8192];
    static uint8_t received[8192];

    for (unsigned i = 0; i < sizeof(totals) / sizeof(totals[0]); i++) {
        long_list(target, totals[i], expected);

        Message *reply;
        Message *status;
        send_bytes(target, "\x06\x2A\x00", 3, &reply, &status);
        int used = 0;
        bool full_parts = true;
        bool statuses = true;
        for (;;) {
            statuses = statuses && same_bytes(status->message, status->length,
                                              (const uint8_t *)status_ok, strlen(status_ok));
            if (used + reply->length > (int)sizeof(received)) {
                break;
            }
            memcpy(received + used, reply->message, reply->length);
            used += reply->length;
            if (reply->last_part) {
                break;
            }
            full_parts = full_parts && (reply->length == HTTP_MAX_REPLY_BYTES);
            quiet_begin();
            target->get_more_data(&reply, &status);
            quiet_end();
        }
        checks += 3;
        if (!same_bytes(received, used, expected, totals[i])) {
            failures++;
            printf("FAIL query of %d bytes returned %d\n", totals[i], used);
        }
        if (!full_parts) {
            failures++;
            printf("FAIL query of %d bytes: a part before the last one was not full\n", totals[i]);
        }
        if (!statuses) {
            failures++;
            printf("FAIL query of %d bytes: status\n", totals[i]);
        }
        run_more_expect(target, "after the last part", (const uint8_t *)"", 0, status_no_more);
    }
}

// Answers one request with its body, so that a raw exchange returns what was sent.
// The request has to say that the body is JSON.
static void echo_request_body(LoopbackEndpoint& endpoint)
{
    int client = endpoint.accept_connection();
    char request[1024] = {};
    int used = 0;

    while (client >= 0 && used < (int)sizeof(request) - 1) {
        const char *body = strstr(request, "\r\n\r\n");
        const char *length = strstr(request, "Content-Length: ");
        if (body && (!length || (int)strlen(body + 4) >= atoi(length + 16))) {
            if (!strstr(request, "\r\nContent-Type: application/json\r\n")) {
                _exit(5);
            }
            char response[1200];
            int size = snprintf(response, sizeof(response), "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%s",
                                (int)strlen(body + 4), body + 4);
            if (send(client, response, size, MSG_NOSIGNAL) != size) {
                _exit(3);
            }
            shutdown(client, SHUT_WR);
            close(client);
            _exit(0);
        }
        int n = recv(client, request + used, sizeof(request) - 1 - used, 0);
        if (n <= 0) {
            _exit(2);
        }
        used += n;
    }
    _exit(4);
}

// A server may reply with a plain value. The body that holds it is a JSON body: its value
// can be queried, binary data is refused, and an exchange sends it back.
// Sends the body in an exchange, and checks what the server received.
static void send_scalar_body(HttpTarget *target, const char *expected)
{
    Message *reply;
    Message *status;
    LoopbackEndpoint endpoint;

    checks++;
    if (!endpoint.port() || !endpoint.start_listening()) {
        failures++;
        printf("FAIL scalar peer setup\n");
        return;
    }
    // The body of a request that carries it.
    fflush(stdout);
    pid_t peer = fork();
    if (peer == 0) {
        alarm(10);
        echo_request_body(endpoint);
    }
    uint8_t create[128] = { 6, HTTP_CMD_HEADER_CREATE, 3 };
    int length = snprintf((char *)create + 3, sizeof(create) - 3, "http://127.0.0.1:%u/", endpoint.port());
    send_bytes(target, (const char *)create, length + 3, &reply, &status);
    send_bytes(target, "\x06\x32\x00\x00", 4, &reply, &status);
    expect_text("send a plain value", "body", reply, expected);
    int result = 0;
    checks++;
    if (peer < 0 || waitpid(peer, &result, 0) != peer || !WIFEXITED(result) || WEXITSTATUS(result)) {
        failures++;
        printf("FAIL scalar peer did not finish\n");
    }
}

static void test_scalar_root(HttpTarget *target)
{
    // The parser reads a null as 0. A number at the end of a text needs a byte behind it.
    static const struct {
        const char *text;
        const char *sent;
        const char *reply;
        int reply_length;
    } values[] = {
        { "\"abc\"", "\"abc\"\n", "\x03\x03""abc", 5 },
        { "-7\n",    "-7\n",      "\x01\xF9\xFF\xFF\xFF", 5 },
        { "true\n",  "true\n",    "\x02\x01", 2 },
        { "false\n", "false\n",   "\x02\x00", 2 },
        { "null\n",  "0\n",       "\x01\x00\x00\x00\x00", 5 },
    };

    for (unsigned i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        Message *reply;
        Message *status;
        send_bytes(target, "\x06\x10", 2, &reply, &status);

        char text[16];
        strcpy(text, values[i].text);
        uint8_t handle = 0xFF;
        quiet_begin();
        int tokens = target->create_body_from_json(text, strlen(text), &handle);
        quiet_end();
        checks++;
        if ((tokens != 1) || (handle != 0)) {
            failures++;
            printf("FAIL scalar %u: create body %d\n", i, tokens);
            continue;
        }

        send_bytes(target, "\x06\x2A\x00", 3, &reply, &status);
        expect_bytes("query a plain value", "reply", reply, (const uint8_t *)values[i].reply,
                     values[i].reply_length);
        expect_text("query a plain value", "status", status, status_ok);

        // Each in a child, so that a memory error fails that check only.
        for (int sending = 0; sending <= 1; sending++) {
            checks++;
            fflush(stdout);
            pid_t pid = fork();
            if (pid == 0) {
                alarm(10);
                failures = 0;
                if (sending) {
                    send_scalar_body(target, values[i].sent);
                } else {
                    expect_command(target, "binary data for a plain value", "\x06\x2C\x00zz", 5, status_bad_req);
                }
                fflush(stdout);
                _exit(failures ? 1 : 0);
            }
            int result = 0;
            if (pid < 0 || waitpid(pid, &result, 0) != pid || !WIFEXITED(result) || WEXITSTATUS(result)) {
                failures++;
                printf("FAIL %s, value %u\n", sending ? "send" : "binary data", i);
            }
        }
    }
}

// Clearing the body of a reply leaves an empty object or list, as the reply was.
static void test_reply_clear(HttpTarget *target)
{
    static const struct {
        const char *text;
        uint8_t empty[2];
    } replies[] = {
        { "{\"a\":1}", { HTTP_DATA_OBJECT, 0 } },
        { "[1]",       { HTTP_DATA_ARRAY, 0 } },
    };

    for (unsigned i = 0; i < sizeof(replies) / sizeof(replies[0]); i++) {
        Message *reply;
        Message *status;
        send_bytes(target, "\x06\x10", 2, &reply, &status);

        char text[16];
        strcpy(text, replies[i].text);
        uint8_t handle = 0xFF;
        quiet_begin();
        target->create_body_from_json(text, strlen(text), &handle);
        quiet_end();

        expect_command(target, "clear a reply body", "\x06\x2E\x00", 3, status_ok);
        send_bytes(target, "\x06\x2A\x00", 3, &reply, &status);
        expect_bytes("query a cleared reply body", "reply", reply, replies[i].empty, 2);
        expect_text("query a cleared reply body", "status", status, status_ok);
    }
}

int main(int argc, char **argv)
{
    if ((argc > 1) && (strcmp(argv[1], "--slow-server") == 0)) {
        // A server that dies early must fail a check, not end the run unreported.
        signal(SIGPIPE, SIG_IGN);
        test_slow_receiver();
        test_stalled_receiver();
        test_stalled_receiver_coarse_slices();
        test_silent_server();
        printf("Slow server: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if ((argc > 1) && (strcmp(argv[1], "--connect-cleanup") == 0)) {
        test_connect_cleanup();
        printf("Connect cleanup: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    HttpTarget *target = (HttpTarget *)command_targets[6];
    if (target && (argc > 1) && (strcmp(argv[1], "--integer-widths") == 0)) {
        test_integer_widths(target);
        printf("Integer widths: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    if (!target) {
        printf("FAIL target 6 was not registered\n");
        return 1;
    }

    if ((argc > 1) && (strcmp(argv[1], "--worker") == 0)) {
        signal(SIGPIPE, SIG_IGN);
        test_abort_after_done(target);
        test_abort_stalled_response(target);
        test_abort_stalled_request(target);
        test_trickle(target);
        test_abort_streaming_response(target);
        test_aborted_streams_then_reset(target);
        test_abort_stalled_connect(target);
        test_queue_behind_lookup(target);
        test_slow_lookup(target);
        test_trickle_request(target);
        test_abort_reading_server(target);
        checks++;
        if (uci_socket_closes) {
            failures++;
            printf("FAIL %d sockets were closed by the UCI Server task\n", uci_socket_closes);
        }
        printf("Worker: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--short-commands") == 0)) {
        test_short_commands(target);
        printf("Short commands: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--path-limits") == 0)) {
        test_path_limits(target);
        printf("Path limits: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--nesting-depth") == 0)) {
        test_nesting_encoded(target);
        test_nesting_commands(target);
        test_nesting_parser(target);
        test_nesting_reply(target);
        printf("Nesting depth: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--query-continuation") == 0)) {
        test_query_continuation(target);
        printf("Query continuation: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--scalar-root") == 0)) {
        test_scalar_root(target);
        test_reply_clear(target);
        printf("Scalar root: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--response-completion") == 0)) {
        test_response_completion(target, argc > 2 ? atoi(argv[2]) : -1);
        printf("Response completion: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--bodyless-responses") == 0)) {
        signal(SIGPIPE, SIG_IGN);
        test_bodyless_responses(target);
        printf("Bodyless responses: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--response-boundaries") == 0)) {
        test_response_boundaries(target);
        test_header_boundaries(target);
        printf("Response boundaries: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--response-cleanup") == 0)) {
        test_response_cleanup(target);
        printf("Response cleanup: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    if ((argc > 1) && (strcmp(argv[1], "--body-removal") == 0)) {
        test_body_removal(target);
        printf("Body removal: %d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }

    test_headers(target);
    test_legacy_body_object(target);
    test_legacy_body_array(target);
    run_expect_empty(target, "free legacy body 0", &c_cmd_body_free_00, status_ok);
    run_expect_empty(target, "free legacy body 1", &c_cmd_body_free_01, status_ok);
    test_structured_body_add(target);
    test_external_json(target);
    test_free_all(target);
    test_integer_widths(target);
    test_body_clear(target);
    test_body_removal(target);

    if ((argc > 1) && (strcmp(argv[1], "--network") == 0)) {
        run_network_smoke(target);
    } else {
        printf("Skipping optional network exchange smoke test. Use --network to run it.\n");
    }

    if (failures) {
        printf("FAIL: %d of %d checks failed\n", failures, checks);
        return 1;
    }

    printf("PASS: %d checks\n", checks);
    return 0;
}

// stubs
void outbyte(int b)
{
    fputc(b, stdout);
}
