#ifndef TCP_PORT_REUSE_H
#define TCP_PORT_REUSE_H

#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"
#include "lwip/prot/ip4.h"
#include "lwip/prot/tcp.h"

// A client may use its port again for a new connection while the device still holds the old one in TIME-WAIT,
// which lasts 120 s. lwIP answers that SYN with an acknowledgement of the old connection, so the client repeats
// it and waits until the old one is gone. RFC 1122, 4.2.2.13, lets a SYN with a higher sequence number open the
// new connection. Only the sequence number of the client's SYN is checked; the old connection is then dropped.
// Called for each IPv4 packet before lwIP takes it (LWIP_HOOK_IP4_INPUT), in the tcpip task.
static inline void tcp_release_time_wait(const struct pbuf *p)
{
    const struct ip_hdr *ip = (const struct ip_hdr *)p->payload;
    const u16_t ip_length = IPH_HL_BYTES(ip);
    if ((IPH_PROTO(ip) != IP_PROTO_TCP) || (p->len < ip_length + TCP_HLEN)) {
        return;
    }
    const struct tcp_hdr *tcp = (const struct tcp_hdr *)((const u8_t *)ip + ip_length);
    if ((TCPH_FLAGS(tcp) & (TCP_SYN | TCP_ACK | TCP_RST | TCP_FIN)) != TCP_SYN) {
        return;
    }
    for (struct tcp_pcb *pcb = tcp_tw_pcbs; pcb; pcb = pcb->next) {
        if ((pcb->remote_port == lwip_ntohs(tcp->src)) && (pcb->local_port == lwip_ntohs(tcp->dest)) &&
            (ip_2_ip4(&pcb->remote_ip)->addr == ip->src.addr) && (ip_2_ip4(&pcb->local_ip)->addr == ip->dest.addr)) {
            if (TCP_SEQ_GT(lwip_ntohl(tcp->seqno), pcb->rcv_nxt)) {
                tcp_abort(pcb); // sends nothing in TIME-WAIT
            }
            return;
        }
    }
}

#endif
