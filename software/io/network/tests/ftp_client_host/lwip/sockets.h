// lwIP's socket API as the FTP client uses it, on the host's own sockets, for
// ftp_list_test.cpp.
#ifndef FTP_CLIENT_HOST_SOCKETS_H
#define FTP_CLIENT_HOST_SOCKETS_H
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#define lwip_close close
#define lwip_connect connect
#define lwip_gethostbyname_r gethostbyname_r
#endif
