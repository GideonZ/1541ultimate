#ifndef TCP_PORT_REUSE_H
#define TCP_PORT_REUSE_H

#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/tcp.h"

// A client may use its port again for a new connection while the device still holds the old one in TIME-WAIT,
// which lasts 120 s. lwIP answers that SYN with an acknowledgement of the old connection, so the client repeats
// it and waits until the old one is gone. RFC 9293, 3.6.1, lets a SYN with a higher sequence number open the new
// connection, if the device also starts above the last sequence number it used on the old one.
// A client with a lower number answers the acknowledgement with a reset. lwIP ignores it (RFC 1337); here it ends the
// old connection if its number is exactly the expected one (RFC 9293, 3.10.7.4), and the repeated SYN is accepted.

// The end of an old connection that was dropped. Used under lwIP's core lock only.
static u32_t tcp_reuse_end;
static bool tcp_reuse_pending = false;

// The first sequence number of a connection (LWIP_HOOK_TCP_ISN). It goes up with the time, as in lwIP's tcp_next_iss().
static inline u32_t tcp_first_sequence(void)
{
    static u32_t first = 6510;
    first += tcp_ticks;
    if (tcp_reuse_pending && !TCP_SEQ_GT(first, tcp_reuse_end)) {
        first = tcp_reuse_end + 1;
    }
    tcp_reuse_pending = false;
    return first;
}

// Drops the old connection, so that the listener sees the SYN that is here or comes next.
// Called for each IPv4 packet before lwIP takes it (LWIP_HOOK_IP4_INPUT), in the tcpip task.
static inline void tcp_release_time_wait(const struct pbuf *p)
{
    const struct ip_hdr *ip = (const struct ip_hdr *)p->payload;
    const u16_t ip_length = IPH_HL_BYTES(ip);
    if ((IPH_PROTO(ip) != IP_PROTO_TCP) || (p->len < ip_length + TCP_HLEN)) {
        return;
    }
    const struct tcp_hdr *tcp = (const struct tcp_hdr *)((const u8_t *)ip + ip_length);
    const u32_t seqno = lwip_ntohl(tcp->seqno);
    const bool reset = (TCPH_FLAGS(tcp) & TCP_RST) != 0;
    if (!reset && ((TCPH_FLAGS(tcp) & (TCP_SYN | TCP_ACK | TCP_FIN)) != TCP_SYN)) {
        return;
    }
    for (struct tcp_pcb *pcb = tcp_tw_pcbs; pcb; pcb = pcb->next) {
        if ((pcb->remote_port == lwip_ntohs(tcp->src)) && (pcb->local_port == lwip_ntohs(tcp->dest)) &&
            (ip_2_ip4(&pcb->remote_ip)->addr == ip->src.addr) && (ip_2_ip4(&pcb->local_ip)->addr == ip->dest.addr)) {
            if (reset ? (seqno == pcb->rcv_nxt) : TCP_SEQ_GT(seqno, pcb->rcv_nxt)) {
                if (!tcp_reuse_pending || TCP_SEQ_GT(pcb->snd_nxt, tcp_reuse_end)) {
                    tcp_reuse_end = pcb->snd_nxt;
                }
                tcp_reuse_pending = true;
                tcp_abort(pcb); // sends nothing in TIME-WAIT
            }
            return;
        }
    }
}

#endif
