/* OpenOCD 'remote_bitbang' server for tb_jtag_cosim (VHPIDIRECT).
 * jtag_poll() returns the next setting of the pins as 4*tck + 2*tms + tdi,
 * -1 when there is nothing to do, or -2 when OpenOCD has disconnected. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

static int fd = -1;
static char rx[4096], tx[4096];
static int rx_len, rx_pos, tx_len;

static void flush_tx(void)
{
    int done = 0;
    while (done < tx_len) {
        int n = write(fd, tx + done, tx_len - done);
        if (n > 0) done += n;
        else if (errno != EAGAIN) break;
    }
    tx_len = 0;
}

static void open_port(int port)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    int one = 1, s = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 1)) {
        perror("remote_bitbang");
        exit(1);
    }
    fd = accept(s, NULL, NULL);
    close(s);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    fcntl(fd, F_SETFL, O_NONBLOCK);
}

int32_t jtag_poll(int32_t port, int32_t tdo)
{
    if (fd < 0)
        open_port(port);
    for (;;) {
        if (rx_pos == rx_len) {
            flush_tx();
            rx_pos = 0;
            rx_len = read(fd, rx, sizeof(rx));
            if (rx_len == 0) return -2;
            if (rx_len < 0) {
                rx_len = 0;
                return errno == EAGAIN ? -1 : -2;
            }
        }
        char c = rx[rx_pos++];
        if (c >= '0' && c <= '7') return c - '0';
        if (c == 'R') {
            tx[tx_len++] = '0' + (tdo & 1);
            if (tx_len == sizeof(tx)) flush_tx();
        }
        if (c == 'Q') return -2;
        /* other characters: LED, resets and delays; not used */
    }
}
