// What a listener does with SYNs when TCP_LISTEN_BACKLOG is on, and with a port that is used again, against lwIP's own tcp.c,
// tcp_in.c and tcp_out.c (built by the Makefile with the firmware's pool sizes and its
// TCP_LISTEN_BACKLOG). Segments are injected through ip_input() and what lwIP sends is read
// from the netif's output.
//
// What decides the listen() backlogs in the firmware:
//
//  * A connection counts against its listener's backlog from the moment its SYN arrives
//    (tcp_listen_input() increments accepts_pending), not when the handshake completes,
//    and until the application accepts it. Established connections nobody has accepted
//    and connections whose handshake never finished share the one count.
//  * At the backlog a SYN gets no answer at all and its caller retries on its own schedule.
//    A half-open connection is dropped TCP_SYN_RCVD_TIMEOUT (20 s) after the last segment
//    from its caller. The cases below print how long a listener stays shut; they do not
//    assert a lower bound, so a later mitigation does not turn them red.
//
// Without the option (the build the firmware had) the backlog is not applied: every
// established connection waits for accept() holding one of the shared netconns, which is
// what starved the other services, and half-open connections take PCBs from the one pool
// of MEMP_NUM_TCP_PCB until no listener and no outgoing connection has one.
//
// The listeners below mirror the firmware's listen() calls; the Makefile (fw-listen-check)
// stops the build when a call no longer passes the number written here. Everything that
// is netconn-layer behaviour (sockets, FreeRTOS mailboxes, the FTP data connection) is
// arithmetic in this file, not run.

#include "../../usb/tests/host_test/host_test.h"

extern "C" {
#include "lwip/netif.h"
#include "lwip/ip4.h"
#include "lwip/ip4_addr.h"
#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/pbuf.h"
#include "lwip/timeouts.h"
#include "lwip/init.h"
}
#include <string.h>

#ifndef TCP_LISTEN_BACKLOG
#error "TCP_LISTEN_BACKLOG is not defined"
#endif

#include "../tcp_port_reuse.h"

// network_interface.cc's adapter
extern "C" int ultimate_ip4_input(struct pbuf *p, struct netif *)
{
    tcp_release_time_wait(p);
    return 0;
}

extern "C" u32_t ultimate_tcp_isn(void)
{
    return tcp_first_sequence();
}

static u32_t g_now_ms = 0;
extern "C" u32_t sys_now(void) { return g_now_ms; }

namespace {

const uint16_t kFlagFin = 0x01, kFlagSyn = 0x02, kFlagRst = 0x04, kFlagAck = 0x10;

struct Segment {
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint8_t flags;
};

std::vector<Segment> g_sent;
std::vector<struct tcp_pcb *> g_unaccepted; // what the accept callback was given

err_t capture(struct netif *, struct pbuf *p, const ip4_addr_t *)
{
    uint8_t buf[128];
    u16_t n = pbuf_copy_partial(p, buf, sizeof(buf), 0);
    if (n >= 40 && buf[9] == 6) {
        const uint8_t *t = buf + 20;
        Segment s;
        s.sport = (t[0] << 8) | t[1];
        s.dport = (t[2] << 8) | t[3];
        s.seq = ((uint32_t)t[4] << 24) | (t[5] << 16) | (t[6] << 8) | t[7];
        s.ack = ((uint32_t)t[8] << 24) | (t[9] << 16) | (t[10] << 8) | t[11];
        s.flags = t[13];
        g_sent.push_back(s);
    }
    return ERR_OK;
}

// As the netconn layer's accept_function() does: tcp_input() has released the SYN's count
// when the handshake completed, and the connection counts again until netconn_accept().
err_t on_accept(void *, struct tcp_pcb *newpcb, err_t)
{
    if (newpcb == NULL) { // lwIP passes NULL when the PCB pool is exhausted
        return ERR_VAL;
    }
    tcp_backlog_delayed(newpcb);
    g_unaccepted.push_back(newpcb); // accepted by the application later, or never
    return ERR_OK;
}

const uint32_t kServer = PP_HTONL(0x0a000001);
const uint32_t kClient = PP_HTONL(0x0a000064);
const uint32_t kOther = PP_HTONL(0x0a000065);

struct IpHeader {
    uint32_t from = kClient, to = kServer;
    uint8_t protocol = 6;
    int options = 0; // bytes, a multiple of 4
};

struct Rig {
    struct netif nif;
    Rig()
    {
        static bool initialised = (lwip_init(), true);
        (void)initialised;
        memset(&nif, 0, sizeof(nif));
        nif.ip_addr.addr = kServer;
        nif.netmask.addr = PP_HTONL(0xffffff00);
        nif.flags = NETIF_FLAG_UP | NETIF_FLAG_LINK_UP;
        nif.mtu = 1500;
        nif.output = capture;
        nif.input = ip_input;
        netif_list = &nif;
        netif_default = &nif;
        g_sent.clear();
        g_unaccepted.clear();
    }
    ~Rig()
    {
        while (tcp_active_pcbs) {
            tcp_abort(tcp_active_pcbs);
        }
        while (tcp_tw_pcbs) {
            tcp_abort(tcp_tw_pcbs);
        }
        while (tcp_listen_pcbs.listen_pcbs) {
            tcp_close((struct tcp_pcb *)tcp_listen_pcbs.listen_pcbs);
        }
        netif_list = NULL;
        netif_default = NULL;
    }
    void inject(uint16_t sport, uint16_t dport, uint32_t seq, uint32_t ack, uint8_t flags,
                const IpHeader &ip = IpHeader())
    {
        uint8_t f[60];
        const int length = 40 + ip.options;
        memset(f, 0, sizeof(f));
        f[0] = 0x45 + ip.options / 4;
        f[2] = 0;
        f[3] = length;
        f[8] = 64;
        f[9] = ip.protocol;
        memcpy(f + 12, &ip.from, 4);
        memcpy(f + 16, &ip.to, 4);
        memset(f + 20, 1, ip.options); // no-operation
        uint8_t *t = f + 20 + ip.options;
        t[0] = sport >> 8; t[1] = sport;
        t[2] = dport >> 8; t[3] = dport;
        for (int i = 0; i < 4; i++) {
            t[4 + i] = seq >> (24 - 8 * i);
            t[8 + i] = ack >> (24 - 8 * i);
        }
        t[12] = 5 << 4;
        t[13] = flags;
        t[14] = 0x10; // window 4096
        struct pbuf *p = pbuf_alloc(PBUF_RAW, length, PBUF_RAM);
        memcpy(p->payload, f, length);
        nif.input(p, &nif);
    }
};

// Time as the firmware's tcp timer sees it: 250 ms steps.
void advance_ms(u32_t ms)
{
    for (u32_t t = 0; t < ms; t += TCP_TMR_INTERVAL) {
        g_now_ms += TCP_TMR_INTERVAL;
        tcp_tmr();
    }
}

struct tcp_pcb *listen_on(uint16_t port, u8_t backlog)
{
    struct tcp_pcb *pcb = tcp_new();
    tcp_bind(pcb, IP_ANY_TYPE, port);
    struct tcp_pcb *l = tcp_listen_with_backlog(pcb, backlog);
    tcp_accept(l, on_accept);
    return l;
}

// One caller: its own source port, so its own connection.
struct Client {
    Rig &rig;
    uint16_t sport, dport;
    uint32_t iss, server_iss = 0;
    Client(Rig &r, uint16_t s, uint16_t d) : rig(r), sport(s), dport(d), iss(1000 * s) { }
    // True when the SYN was answered with a SYN-ACK.
    bool syn()
    {
        g_sent.clear();
        rig.inject(sport, dport, iss, 0, kFlagSyn);
        for (const Segment &s : g_sent) {
            if (s.dport == sport && s.flags == (kFlagSyn | kFlagAck)) {
                server_iss = s.seq;
                return true;
            }
        }
        return false;
    }
    // The third segment of the handshake: the connection is established, and handed to the
    // accept callback.
    void ack()
    {
        rig.inject(sport, dport, iss + 1, server_iss + 1, kFlagAck);
    }
};

struct Listener {
    const char *name;
    uint16_t port;
    u8_t backlog;
};

// The firmware's listen() calls (see the Makefile's fw-listen-check):
//   HTTP    network/httpd.cc, HTTP_LISTEN_BACKLOG               DEFAULT_ACCEPTMBOX_SIZE
//   FTP     network/ftpd.cc, control connection                 FTPD_MAX_SESSIONS
//   telnet  network/socket_gui.cc, TELNET_LISTEN_BACKLOG        DEFAULT_ACCEPTMBOX_SIZE
//   DMA     network/socket_dma.cc, port 64                      unchanged
//   modem   io/acia/listener_socket.cc                          unchanged
//   pasv    network/ftpd.cc, FTP passive data listener         unchanged
const Listener kListeners[] = {
    { "http", 80, 8 }, { "ftp", 21, 4 }, { "telnet", 23, 8 }, { "dma", 64, 5 },
    { "modem", 3000, 5 }, { "pasv", 40500, 2 },
};

void for_each_listener(void (*check)(const Listener &))
{
    for (const Listener &l : kListeners) {
        check(l);
    }
}

// `n` callers complete the handshake and the application never accepts.
void fill_established(Rig &rig, const Listener &l, int n, uint16_t base)
{
    for (int i = 0; i < n; i++) {
        Client c(rig, base + i, l.port);
        ASSERT_TRUE(c.syn());
        c.ack();
    }
}

// `n` callers send a SYN, get the SYN-ACK and never answer.
void fill_half_open(Rig &rig, const Listener &l, int n, uint16_t base)
{
    for (int i = 0; i < n; i++) {
        Client c(rig, base + i, l.port);
        ASSERT_TRUE(c.syn());
    }
}

} // namespace

// The fault the option fixes: connections nobody accepts take shared netconns without
// limit. With the option each listener holds `backlog` of them and the SYN after that is
// not answered; once the application accepts one the next caller is let in.
static void established_unaccepted_are_bounded(const Listener &l)
{
    Rig rig;
    struct tcp_pcb *lp = listen_on(l.port, l.backlog);
    fill_established(rig, l, l.backlog, 40000);
    ASSERT_EQ((int)g_unaccepted.size(), (int)l.backlog);
    Client over(rig, 41000, l.port);
    EXPECT_FALSE(over.syn()); // fails on a build without the option: it is answered
    if (!g_unaccepted.empty()) {
        tcp_backlog_accepted(g_unaccepted[0]); // what netconn_accept() does
        Client next(rig, 41001, l.port);
        EXPECT_TRUE(next.syn());
    }
    (void)lp;
}

TEST(tcp_backlog, established_unaccepted_are_bounded)
{
    for_each_listener(established_unaccepted_are_bounded);
}

// Fewer half-open callers than the backlog leave the listener open to a caller that
// completes its handshake.
static void half_open_below_backlog_do_not_block(const Listener &l)
{
    Rig rig;
    listen_on(l.port, l.backlog);
    fill_half_open(rig, l, l.backlog - 1, 40000);
    Client c(rig, 41000, l.port);
    EXPECT_TRUE(c.syn());
    c.ack();
    EXPECT_EQ((int)g_unaccepted.size(), 1);
}

TEST(tcp_backlog, half_open_below_backlog_do_not_block)
{
    for_each_listener(half_open_below_backlog_do_not_block);
}

// The limit, measured: `backlog` half-open callers and the next SYN is not answered until
// the first of them is dropped. Printed, with an upper bound only. A caller that sends its
// SYN again inside 20 s keeps its half-open connection alive, so the second line is longer.
static u32_t shut_for_ms(const Listener &l, bool resend)
{
    Rig rig;
    listen_on(l.port, l.backlog);
    std::vector<Client> half;
    for (int i = 0; i < l.backlog; i++) {
        half.push_back(Client(rig, 40000 + i, l.port));
        ASSERT_TRUE(half.back().syn());
    }
    Client c(rig, 41000, l.port);
    u32_t ms = 0, since_resend = 0;
    while (ms < 3 * TCP_SYN_RCVD_TIMEOUT && !c.syn()) {
        advance_ms(TCP_TMR_INTERVAL);
        ms += TCP_TMR_INTERVAL;
        since_resend += TCP_TMR_INTERVAL;
        if (resend && since_resend >= 15000 && ms < 45000) { // inside the 20 s
            since_resend = 0;
            for (Client &h : half) {
                h.syn();
            }
        }
    }
    return ms;
}

static void half_open_at_backlog_shut_until_dropped(const Listener &l)
{
    u32_t plain = shut_for_ms(l, false);
    u32_t resent = shut_for_ms(l, true);
    printf("  %-6s backlog %d: %d uncompleted SYNs shut the listener for %u ms, %u ms when re-sent "
           "every 15 s\n", l.name, (int)l.backlog, (int)l.backlog, (unsigned)plain, (unsigned)resent);
    EXPECT_TRUE(plain <= TCP_SYN_RCVD_TIMEOUT + 1000);
}

TEST(tcp_backlog, half_open_at_backlog_shut_until_dropped)
{
    for_each_listener(half_open_at_backlog_shut_until_dropped);
}

// A browser opens up to 6 connections to the HTTP port at once, on every page load. All
// six SYNs have to be answered, before the server has accepted any of them: the backlog
// counts callers from their SYN. With an HTTP backlog of 2 only 2 are.
TEST(tcp_backlog, http_answers_a_browsers_six_simultaneous_connections)
{
    const Listener &http = kListeners[0];
    Rig rig;
    listen_on(http.port, http.backlog);
    int answered = 0;
    for (int i = 0; i < 6; i++) {
        Client c(rig, 40000 + i, http.port);
        answered += c.syn() ? 1 : 0;
    }
    EXPECT_EQ(answered, 6);
}

// Established and half-open callers share the count (printed, not asserted: that a SYN
// is refused at the limit is the behaviour above, and may change).
static void both_kinds_share_the_count(const Listener &l)
{
    if (l.backlog < 2) {
        return;
    }
    Rig rig;
    listen_on(l.port, l.backlog);
    fill_established(rig, l, l.backlog - 1, 40000);
    fill_half_open(rig, l, 1, 41000);
    Client c(rig, 42000, l.port);
    bool answered = c.syn();
    printf("  %-6s %d established + 1 half-open: next SYN %s\n", l.name, (int)l.backlog - 1,
           answered ? "answered" : "not answered");
}

TEST(tcp_backlog, both_kinds_share_the_count)
{
    for_each_listener(both_kinds_share_the_count);
}

// lwIP queues at most DEFAULT_ACCEPTMBOX_SIZE connections for a listener; one beyond it is
// reset when it is queued, so no backlog may exceed it.
TEST(tcp_backlog, no_backlog_exceeds_the_accept_mailbox)
{
    for (const Listener &l : kListeners) {
        EXPECT_TRUE(l.backlog <= DEFAULT_ACCEPTMBOX_SIZE);
    }
}

// Servers that stop accepting: `sessions` connections are accepted and everything queued
// behind them is held. HTTP serves 4 clients, DMA 1. The established connections lwIP
// holds are the netconns they take; the flood beyond the backlog is not answered.
static int hold_stalled_server(Rig &rig, const Listener &l, int sessions, uint16_t base)
{
    listen_on(l.port, l.backlog);
    std::vector<size_t> first;
    int established = 0;
    for (int i = 0; i < sessions + l.backlog + 10; i++) {
        Client c(rig, base + i, l.port);
        if (!c.syn()) {
            continue;
        }
        c.ack();
        established++;
        if (i < sessions) {
            tcp_backlog_accepted(g_unaccepted.back()); // the server took this one
        }
    }
    return established;
}

// The fault of #1139: idle established callers of HTTP and DMA, with their servers not
// accepting, must leave room for the others. The established connections are counted in
// lwIP; what the netconn layer holds besides them is arithmetic, from the sockets in
// the source (file names in lwipopts.h):
//   resident   HTTP, FTP, telnet, DMA listeners, DMA ident, modem listener, syslog   7
//   FTP        one session with a passive transfer: control, listener, data           3
//   telnet     one session                                                            1
TEST(tcp_backlog, idle_http_and_dma_callers_leave_netconns_for_the_others)
{
    Rig rig;
    const Listener *http = &kListeners[0], *dma = &kListeners[3];
    int held = hold_stalled_server(rig, *http, 4, 40000) + hold_stalled_server(rig, *dma, 1, 43000);
    const int resident = 7, ftp_transfer = 3, telnet = 1;
    int total = resident + ftp_transfer + telnet + held;
    printf("  netconns: %d held by HTTP and DMA callers, %d of %d in all\n", held, total,
           MEMP_NUM_NETCONN);
    EXPECT_EQ(held, 4 + http->backlog + 1 + dma->backlog);
    EXPECT_TRUE(total <= MEMP_NUM_NETCONN);
}

// Half-open connections take PCBs, not netconns, and flooding every listener must leave
// PCBs for outgoing connections. 8 accepted sessions (HTTP 4, DMA 1, FTP control and data
// 2, telnet 1), then more SYNs than each backlog to every listener, then a new socket.
TEST(tcp_backlog, flooding_every_listener_leaves_a_pcb_for_outgoing_connections)
{
    Rig rig;
    for (const Listener &l : kListeners) {
        listen_on(l.port, l.backlog);
    }
    const int sessions[] = { 4, 0, 1, 1, 0, 0 }; // http, ftp, telnet, dma, modem, pasv
    const int ftp_sessions = 2;
    uint16_t port = 30000;
    for (size_t i = 0; i < sizeof(kListeners) / sizeof(kListeners[0]); i++) {
        int n = sessions[i] + (i == 1 ? ftp_sessions : 0);
        for (int k = 0; k < n; k++) {
            Client c(rig, port++, kListeners[i].port);
            ASSERT_TRUE(c.syn());
            c.ack();
            tcp_backlog_accepted(g_unaccepted.back());
        }
    }
    for (const Listener &l : kListeners) {
        for (int k = 0; k < 40; k++) {
            Client c(rig, port++, l.port);
            c.syn();
        }
    }
    struct tcp_pcb *p = tcp_new();
    printf("  after the flood a new socket %s\n", p ? "gets a PCB" : "gets none");
    EXPECT_TRUE(p != NULL); // fails with the option off, or with fewer PCBs
    if (p) {
        tcp_abort(p);
    }
}

// A connection that the server closes first stays in TIME-WAIT. Returns the client's next sequence number.
static uint32_t leave_in_time_wait(Rig &rig, uint16_t sport, uint16_t dport)
{
    Client c(rig, sport, dport);
    EXPECT_TRUE(c.syn());
    c.ack();
    tcp_backlog_accepted(g_unaccepted.back());
    tcp_close(g_unaccepted.back());
    rig.inject(sport, dport, c.iss + 1, c.server_iss + 2, kFlagFin | kFlagAck);
    EXPECT_TRUE((tcp_tw_pcbs != NULL) && (tcp_active_pcbs == NULL));
    return c.iss + 2;
}

static int time_wait_count()
{
    int n = 0;
    for (struct tcp_pcb *p = tcp_tw_pcbs; p; p = p->next) {
        n++;
    }
    return n;
}

// A client that uses its port again gets its connection at once, and only its own old one is dropped.
TEST(tcp_port_reuse, new_connection_from_a_port_in_time_wait)
{
    Rig rig;
    listen_on(80, 8);
    leave_in_time_wait(rig, 40000, 80);
    const uint32_t next = leave_in_time_wait(rig, 40001, 80);
    leave_in_time_wait(rig, 40002, 80);
    ASSERT_EQ(time_wait_count(), 3);
    Client again(rig, 40001, 80);
    again.iss = next + 100000;
    EXPECT_TRUE(again.syn()); // fails without the hook
    EXPECT_EQ(time_wait_count(), 2);
    const int accepted = (int)g_unaccepted.size();
    again.ack();
    EXPECT_EQ((int)g_unaccepted.size(), accepted + 1);
}

// The device's first sequence number is above everything the old connection used, however much it sent.
TEST(tcp_port_reuse, sequence_numbers_go_on_above_the_old_connection)
{
    Rig rig;
    listen_on(80, 8);
    const uint32_t sent[] = { 0, 10000000, 1500000000 };
    for (uint32_t bytes : sent) {
        const uint32_t next = leave_in_time_wait(rig, 40000, 80);
        ASSERT_EQ(time_wait_count(), 1);
        tcp_tw_pcbs->snd_nxt += bytes;
        const uint32_t old_end = tcp_tw_pcbs->snd_nxt;
        Client again(rig, 40000, 80);
        again.iss = next + 100000;
        ASSERT_TRUE(again.syn());
        EXPECT_TRUE(TCP_SEQ_GT(again.server_iss, old_end));
        Client other(rig, 40001, 80); // the numbers of later connections go on from there
        ASSERT_TRUE(other.syn());
        EXPECT_TRUE(TCP_SEQ_GEQ(other.server_iss, again.server_iss));
        while (tcp_active_pcbs) {
            tcp_abort(tcp_active_pcbs);
        }
    }
}

// The client's new sequence number can be lower than the old one. The device then acknowledges the old connection, the
// client resets it with the number from that acknowledgement, and repeats its SYN.
TEST(tcp_port_reuse, new_connection_with_a_lower_sequence_number)
{
    Rig rig;
    listen_on(80, 8);
    const uint32_t next = leave_in_time_wait(rig, 40000, 80);
    const uint32_t old_end = tcp_tw_pcbs->snd_nxt;
    Client again(rig, 40000, 80);
    again.iss = next - 100000000;
    EXPECT_FALSE(again.syn());
    ASSERT_EQ((int)g_sent.size(), 1);
    EXPECT_EQ(g_sent[0].flags, kFlagAck);
    rig.inject(40000, 80, g_sent[0].ack, 0, kFlagRst);
    EXPECT_EQ(time_wait_count(), 0);
    ASSERT_TRUE(again.syn());
    EXPECT_TRUE(TCP_SEQ_GT(again.server_iss, old_end));
}

// The listener has no room for the first SYN. Another port that is used again must not lower the number for it.
TEST(tcp_port_reuse, sequence_number_is_kept_for_a_syn_that_was_dropped)
{
    Rig rig;
    listen_on(80, 8);
    listen_on(21, 1);
    const uint32_t next_other = leave_in_time_wait(rig, 40001, 80);
    const uint32_t next = leave_in_time_wait(rig, 40000, 21);
    tcp_tw_pcbs->snd_nxt += 50000000; // the newest is the first in the list
    const uint32_t old_end = tcp_tw_pcbs->snd_nxt;
    Client busy(rig, 41000, 21);
    ASSERT_TRUE(busy.syn());
    Client again(rig, 40000, 21);
    again.iss = next + 100000;
    EXPECT_FALSE(again.syn());
    tcp_abort(tcp_active_pcbs);
    Client other(rig, 40001, 80);
    other.iss = next_other + 100000;
    ASSERT_TRUE(other.syn());
    ASSERT_TRUE(again.syn());
    EXPECT_TRUE(TCP_SEQ_GT(again.server_iss, old_end));
}

// Only a TCP segment between the same two addresses and ports counts, wherever its header starts.
TEST(tcp_port_reuse, other_addresses_protocols_and_ip_options)
{
    Rig rig;
    listen_on(80, 8);
    const uint32_t next = leave_in_time_wait(rig, 40000, 80);
    IpHeader from, to, udp, options;
    from.from = kOther;
    to.to = kOther;
    udp.protocol = 17;
    options.options = 4;
    rig.inject(40000, 80, next + 100000, 0, kFlagSyn, from);
    rig.inject(40000, 80, next + 100000, 0, kFlagSyn, to);
    rig.inject(40000, 80, next + 100000, 0, kFlagSyn, udp);
    EXPECT_EQ(time_wait_count(), 1);
    rig.inject(40000, 80, next + 100000, 0, kFlagSyn, options);
    EXPECT_EQ(time_wait_count(), 0);
}

// A late copy of the first SYN, and other segments of the old connection, leave it as it is.
TEST(tcp_port_reuse, old_segments_leave_time_wait_alone)
{
    Rig rig;
    listen_on(80, 8);
    const uint32_t next = leave_in_time_wait(rig, 40000, 80);
    const int kinds[] = { kFlagAck, kFlagFin | kFlagAck, kFlagRst, kFlagSyn | kFlagAck };
    for (int flags : kinds) {
        rig.inject(40000, 80, next + 100000, 1, flags);
        EXPECT_EQ(time_wait_count(), 1);
    }
    rig.inject(40000, 80, next - 2, 0, kFlagSyn);
    rig.inject(40000, 80, next, 0, kFlagSyn); // not above what the device expects
    rig.inject(40000, 21, next + 100000, 0, kFlagSyn);
    rig.inject(40001, 80, next + 100000, 0, kFlagSyn);
    EXPECT_EQ(time_wait_count(), 1);
}
