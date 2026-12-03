// lwIP configuration for the TCP backlog test: the real core tcp.c, tcp_in.c and tcp_out.c
// are compiled (see the Makefile) with static pools, as on the device, without a socket
// layer. The options that decide what a listener does with SYNs are the firmware's own,
// taken from software/network/config/lwipopts.h by the Makefile (fw_tcp_opts.h).
#define NO_SYS 1
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_TCP 1
#define LWIP_UDP 0
#define LWIP_RAW 0
#define LWIP_ICMP 0
#define LWIP_ARP 0
#define LWIP_ETHERNET 0
#define LWIP_DNS 0
#define LWIP_DHCP 0
#define LWIP_AUTOIP 0
#define LWIP_IGMP 0
#define LWIP_STATS 0
#define CHECKSUM_CHECK_IP 0
#define CHECKSUM_CHECK_TCP 0
#define LWIP_DONT_PROVIDE_BYTEORDER_FUNCTIONS
#define MEM_LIBC_MALLOC 1
#define MEMP_MEM_MALLOC 0
#define MEM_ALIGNMENT 8
#define SYS_LIGHTWEIGHT_PROT 0

#include "fw_tcp_opts.h"
