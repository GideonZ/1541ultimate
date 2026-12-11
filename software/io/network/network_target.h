/*
 * network_target.h
 *
 *  Created on: Jul 22, 2015
 *      Author: Gideon
 */

#ifndef IO_NETWORK_NETWORK_TARGET_H_
#define IO_NETWORK_NETWORK_TARGET_H_

#include "command_intf.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

#define NET_CMD_IDENTIFY            0x01
#define NET_CMD_GET_INTERFACE_COUNT 0x02
#define NET_CMD_SET_INTERFACE       0x03
#define NET_CMD_GET_NETADDR         0x04
#define NET_CMD_GET_IPADDR          0x05
#define NET_CMD_SET_IPADDR          0x06
#define NET_CMD_OPEN_TCP	        0x07
#define NET_CMD_OPEN_UDP	        0x08
#define NET_CMD_CLOSE_SOCKET        0x09
// OPEN_UDP_LOCAL: OPEN_UDP from a local port of the caller's choice (0 = any free port),
//   03 0A <remote port LE> <local port LE> <host>; the reply is the handle and the bound port.
// Host 0.0.0.0 is not the BSD "any address". It is a socket that only receives:
//   - it takes a datagram from any sender address, as long as the sender used the given
//     remote port as its source port, and drops everything else;
//   - it is bound to every local address, and the command has no way to pick an interface;
//   - broadcasts to the local port from that source port are delivered too (lwIP is built
//     with IP_SOF_BROADCAST_RECV 0). Multicast is not, since the command cannot join a
//     group; only a group the firmware joined for itself would reach it;
//   - WRITE_SOCKET on it is refused with "12,SEND ERROR: <errno>", where errno is the
//     firmware's EDESTADDRREQ (121 on the device, from newlib; the number is the firmware's,
//     not a protocol constant). The reply data is FF FF and nothing is sent.
// The remote port is still required: 0 is refused with "82,PARAMETER(S) OUT OF RANGE".
#define NET_CMD_OPEN_UDP_LOCAL      0x0A
#define NET_CMD_READ_SOCKET         0x10
#define NET_CMD_WRITE_SOCKET        0x11
// 0x12 to 0x15 are taken by the TCP listener commands of the third party
// ultimateii-dos-lib, whose samples send them, so the chunked write takes the
// first code above those rather than a free looking one below them.
#define NET_CMD_WRITE_SOCKET_CHUNK  0x16
// SEND_TO, RECV_FROM and SET_PEER take a UDP handle this target opened (OPEN_UDP or
// OPEN_UDP_LOCAL). Such a socket is connected to the remote port it was opened with, and only
// receives from it, until SET_PEER 0.0.0.0 port 0. SET_PEER does not discard datagrams already
// queued from other senders. At most 8 received datagrams are kept, counted over all UDP
// sockets (MEMP_NUM_NETBUF; the per-socket mailbox, DEFAULT_UDP_RECVMBOX_SIZE, is 16). One
// that arrives when 8 are queued is dropped; the older ones stay.
#define NET_CMD_SEND_TO             0x17
#define NET_CMD_RECV_FROM           0x18
#define NET_CMD_SET_PEER            0x19

#define NET_CMD_BUFSIZE 2048

// Room for every socket lwip can hand out, so the table holds whatever this
// target opens and no client ever meets a limit of its own. lwip's NUM_SOCKETS
// is MEMP_NUM_NETCONN, which is 32 in software/network/config/lwipopts.h;
// network_target.cc checks that the two still agree. See #808.
#define NET_MAX_SOCKETS 32

// The largest payload READ_SOCKET accepts, which is the largest UDP payload
// that can reach the device: 1500 bytes of Ethernet MTU less 20 bytes of IPv4
// header and 8 bytes of UDP header. IP_REASSEMBLY is 0 in
// software/network/config/lwipopts.h, so a datagram above this arrives as
// fragments that are dropped before any socket sees them.
#define NET_MAX_SOCKET_READ 1472

// The largest payload a chunked write accepts, which is the largest UDP payload
// that can leave: IP_FRAG is 0 in software/network/config/lwipopts.h. Stream
// sockets are held to it too, having no framing for chunking to preserve.
#define NET_MAX_SOCKET_WRITE 1472

// The largest reply block the command transport can deliver.
#define NET_MAX_REPLY_BLOCK CMD_MAX_REPLY_BLOCK

// RECV_FROM's first block carries an eight byte header: the count, the source
// address and the source port.
#define NET_RECV_FROM_HEADER 8

// SEND_TO's command is nine bytes of header (target, command, handle, address,
// port) and the datagram, in one command block.
#define NET_SEND_TO_HEADER 9
// The command interface cannot report a command of CMD_MAX_COMMAND_LEN bytes: its write
// pointer stops on the last byte of the buffer (c_cmd_if_command_buffer_end in
// command_if_pkg.vhd), so the longest command it reports is one byte less.
#define NET_SEND_TO_MAX    (CMD_MAX_COMMAND_LEN - 1 - NET_SEND_TO_HEADER)

#if NET_MAX_SOCKET_READ > NET_CMD_BUFSIZE
#error "the socket read buffer cannot hold the largest accepted read"
#endif

#if NET_MAX_SOCKET_WRITE > NET_CMD_BUFSIZE
#error "the socket write buffer cannot hold the largest accepted write"
#endif

// Commands the worker may hold: the one the C64 waits for, and ones that were aborted
// while they still run or wait. With none free, a command fails at once.
#define NET_JOBS 4

// How long a WRITE goes on trying while the link has no free buffer (ENOMEM).
#define NET_SEND_NOMEM_MS 1000

// One command as the worker runs it, with a copy of its bytes.
struct NetJob {
    bool in_use;
    bool done;              // set by the worker; with cancel, under a critical section
    volatile bool cancel;   // set by the UCI Server task
    uint32_t ticket;
    int opened;             // the socket an OPEN made, -1 if none
    Message command;
    uint8_t bytes[CMD_MAX_COMMAND_LEN + 1];
    Message *reply;
    Message *status;
};

// All commands, and the closing of the sockets at a C64 reset, run in order on one worker
// task, which owns the sockets: the UCI Server task never waits for the network, and no
// socket is touched by two tasks. The reply state below (data_message, status_message,
// buffer, read_*) and the socket table belong to the worker. The UCI Server task reads the
// reply state only once the worker has finished the command, as the reply and its Data
// More blocks are handed out; the worker starts no other command meanwhile.
class NetworkTarget : public CommandTarget {
    Message data_message;
    Message status_message;
    uint8_t buffer[NET_CMD_BUFSIZE];

    // A socket read whose payload does not fit one reply block is handed out
    // over several, through the command interface's Data More mechanism. The
    // socket receive happens once, while READ_SOCKET runs, so a later block
    // never touches the socket again and cannot consume the next datagram.
    // These describe what is left of that one payload in `buffer`:
    // read_offset bytes of read_total have been placed in a block already, and
    // read_status is the result to report on the block that ends the reply.
    // `buffer` is shared with open_socket's name resolution, which is safe
    // because parse_command drops any pending reply before it runs a command.
    int read_total;
    int read_offset;
    Message *read_status;

    // A chunked write accumulates in `buffer` until the announced total has
    // arrived, so a payload too large for one command still leaves as one
    // datagram. write_offset bytes of write_total are in, for write_handle.
    uint8_t write_handle;
    int write_total;
    int write_offset;

    // The sockets this target opened, oldest first. It reads, writes and
    // closes only these, so a stale handle cannot reach a socket the firmware
    // opened for itself. Any command handing out a socket must track it here.
    int sockets[NET_MAX_SOCKETS];
    int socket_count;
    // Set for a socket opened with remote 0.0.0.0, which can only receive.
    bool receive_only_flags[NET_MAX_SOCKETS];

    bool track_socket(int socketnr, bool receive_only = false);
    void untrack_socket(int socketnr);
    bool is_datagram_socket(int socketnr);
    bool is_receive_only(int socketnr);
    void set_receive_only(int socketnr, bool receive_only);
    bool is_udp_handle(Message *command);
    bool owns_socket(int socketnr);
    void close_all_sockets(void);

    void open_socket(Message *command, Message **reply, Message **status, int, int host_offset = 4, int local_port = -1);
    void read_socket(Message *command, Message **reply, Message **status);
    void write_socket(Message *command, Message **reply, Message **status);
    void write_socket_chunk(Message *command, Message **reply, Message **status);
    void send_to_socket(int socketnr, uint8_t *src, int length, Message **reply, Message **status);
    void close_socket(Message *command, Message **reply, Message **status);
    void send_to(Message *command, Message **reply, Message **status);
    void recv_from(Message *command, Message **reply, Message **status);
    void set_peer(Message *command, Message **reply, Message **status);
    void start_read_reply(int payload_length, int header_length, Message *result, Message **reply, Message **status);
    void discard_read_reply(void);
    void discard_write_chunk(void);
    volatile bool write_chunk_stale; // set by abort and reset (UCI Server task), acted on by the worker

    NetJob jobs[NET_JOBS];
    NetJob *job;                    // the command the C64 waits for (UCI Server task)
    QueueHandle_t queue;
    TaskHandle_t worker;
    volatile uint32_t resets;       // C64 resets seen by the UCI Server task
    uint32_t resets_closed;         // the count the worker last closed the sockets for
    volatile bool *cancel;          // the running command's (worker)
    int opened_socket;              // set by open_socket (worker)
    volatile int orphan;            // a socket an aborted OPEN made, for the worker to close
    void wake_worker(void);
    bool start_worker(void);
    void cancel_job(void);
    void close_sockets_after_reset(void);
    void close_orphan(void);
    static void worker_task(void *a);
    void execute(Message *command, Message **reply, Message **status);

    Message quick_message;          // the reply of a socket-free command (UCI Server task)
    uint8_t quick_bytes[16];
    void answer_quick(Message *command, Message **reply, Message **status);
public:
	NetworkTarget(int id);
	virtual ~NetworkTarget();

    void parse_command(Message *command, Message **reply, Message **status);
    void deferred_reply(Message **reply, Message **status);
    bool is_quick(Message *command);
    void get_more_data(Message **reply, Message **status);
    void abort(int a);
    void c64_reset(void);
};

#endif /* IO_NETWORK_NETWORK_TARGET_H_ */
