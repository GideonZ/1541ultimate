// FTPClient::list() and DirectoryOnFTP of the firmware, against a small FTP server in this process.
#include <algorithm>
#include <arpa/inet.h>
#include <malloc.h>
#include <new>
#include <stdio.h>
#include <string>
#include <thread>
#include <vector>

#include "ftp_client.h"
#include "ftp_directory.h"
#include "lwip/sockets.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

// What the calling thread has allocated with new, and the most it had at once
static thread_local size_t live, peak;

void *operator new(size_t size)
{
    void *p = malloc(size);
    if (!p) {
        throw std::bad_alloc();
    }
    live += malloc_usable_size(p);
    peak = std::max(peak, live);
    return p;
}
void *operator new[](size_t size) { return operator new(size); }
void operator delete(void *p) noexcept
{
    live -= malloc_usable_size(p);
    free(p);
}
void operator delete[](void *p) noexcept { operator delete(p); }

static int listen_any(uint16_t &port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(a);
    bind(fd, (struct sockaddr *)&a, sizeof(a));
    listen(fd, 1);
    getsockname(fd, (struct sockaddr *)&a, &len);
    port = ntohs(a.sin_port);
    return fd;
}

static void put(int fd, const std::string &s)
{
    for (size_t done = 0; done < s.size(); ) {
        ssize_t n = send(fd, s.data() + done, s.size() - done, MSG_NOSIGNAL);
        if (n <= 0) {
            return;
        }
        done += n;
    }
}

// One session: LIST sends `listing`, or `second` in the directory /second, `piece` bytes at a time, then `reply`.
static void serve(int listener, std::string listing, size_t piece, std::string reply, std::string second)
{
    bool in_second = false;
    int ctrl = accept(listener, NULL, NULL);
    int data_listener = -1;
    std::string line;
    char c;
    put(ctrl, "220 test\r\n");
    while (recv(ctrl, &c, 1, 0) == 1) {
        line += c;
        if (c != '\n') {
            continue;
        }
        if (line.compare(0, 3, "PWD") == 0) {
            put(ctrl, "257 \"/\"\r\n");
        } else if (line.compare(0, 3, "CWD") == 0) {
            in_second = (line == "CWD /second\r\n");
            put(ctrl, "250 ok\r\n");
        } else if (line.compare(0, 4, "PASV") == 0) {
            uint16_t port;
            char text[64];
            data_listener = listen_any(port);
            snprintf(text, sizeof(text), "227 Entering Passive Mode (127,0,0,1,%d,%d)\r\n", port >> 8, port & 255);
            put(ctrl, text);
        } else if (line.compare(0, 4, "LIST") == 0) {
            int data = accept(data_listener, NULL, NULL);
            put(ctrl, "150 here it comes\r\n");
            const std::string &text = in_second ? second : listing;
            for (size_t i = 0; i < text.size(); i += piece) {
                put(data, text.substr(i, piece));
            }
            close(data);
            close(data_listener);
            put(ctrl, reply);
        } else {
            put(ctrl, "221 bye\r\n");
            break;
        }
        line.clear();
    }
    close(ctrl);
}

static void collect(const char *line, void *context)
{
    ((std::vector<std::string> *)context)->push_back(line);
}

static int run(const std::string &listing, size_t piece, std::vector<std::string> &lines,
               const std::string &reply = "226 done\r\n")
{
    uint16_t port;
    int listener = listen_any(port);
    std::thread server(serve, listener, listing, piece, reply, std::string());
    int result = -2;
    {
        FTPClient client;
        if (client.open("127.0.0.1", port) == 0) {
            result = client.list("/games", collect, &lines);
        }
    }
    server.join();
    close(listener);
    return result;
}

static std::string entry(int i)
{
    char text[128];
    snprintf(text, sizeof(text), "-rw-r--r--   1 owner    group        1000 Dec 23 12:00 file%04d.prg\r", i);
    return text;
}

static std::vector<std::string> names_in(DirectoryOnFTP &dir)
{
    std::vector<std::string> names;
    FileInfo info(128);
    while (dir.get_entry(info) == FR_OK) {
        names.push_back(info.lfname);
    }
    return names;
}

// The directory made from a listing: what fits in its budget, or an error
static void directory_tests()
{
    const int count = 2000;
    const size_t budget = 64 * 1024;
    std::string big, small;
    for (int i = 0; i < count; i++) {
        big += entry(i) + "\n";
    }
    small = "total 2\r\ndrwxr-xr-x 2 a b 4096 Dec 23 12:00 .\r\n" + entry(1) + "\n" + entry(2) + "\n";

    uint16_t port;
    int listener = listen_any(port);
    std::thread server(serve, listener, big, 1460, "226 done\r\n", small);
    {
        FTPClient client;
        CHECK(client.open("127.0.0.1", port) == 0);

        // Too big: an error, within the budget (and the client's own buffers), nothing kept
        size_t before = live;
        peak = live;
        DirectoryOnFTP *dir = new DirectoryOnFTP(NULL, budget);
        CHECK(dir->list(&client, "/games") == FR_NOT_ENOUGH_CORE);
        CHECK(peak - before <= budget + 4096);
        CHECK(peak - before >= budget / 2);
        delete dir;
        CHECK(live == before);

        // The rest of the transfer was read, so the same connection goes on
        DirectoryOnFTP second(NULL, budget);
        CHECK(second.list(&client, "/second") == FR_OK);
        CHECK((names_in(second) == std::vector<std::string>{ "file0001.prg", "file0002.prg" }));

        // The same big directory fits in the firmware's budget
        DirectoryOnFTP whole(NULL);
        CHECK(whole.list(&client, "/games") == FR_OK);
        std::vector<std::string> names = names_in(whole);
        CHECK(names.size() == (size_t)count && names.front() == "file0000.prg" && names.back() == "file1999.prg");
    }
    server.join();
    close(listener);
}

int main()
{
    directory_tests();

    // A listing far longer than the buffer, cut in different places
    const int count = 2000;
    std::string listing;
    for (int i = 0; i < count; i++) {
        listing += entry(i) + "\n";
    }
    const size_t pieces[] = { 1, 7, 1023, 1024, 1460, 100000 };
    for (size_t piece : pieces) {
        std::vector<std::string> lines;
        CHECK(run(listing, piece, lines) == 0);
        CHECK(lines.size() == (size_t)count);
        for (size_t i = 0; i < lines.size(); i++) {
            if (lines[i] != entry(i)) {
                CHECK(!"a line differs");
                break;
            }
        }
    }

    std::vector<std::string> lines;
    CHECK(run("", 1, lines) == 0 && lines.empty());

    // The last line without a line feed
    CHECK(run("one\ntwo", 100, lines) == 0);
    CHECK((lines == std::vector<std::string>{ "one", "two" }));

    // A line around and beyond the size of the buffer comes once, cut to what fits
    for (int len = FTP_LIST_BUFFER - 3; len <= FTP_LIST_BUFFER * 3; len += (len < FTP_LIST_BUFFER + 2) ? 1 : 500) {
        lines.clear();
        CHECK(run("one\n" + std::string(len, 'x') + "\ntwo\n", 100000, lines) == 0);
        CHECK(lines.size() == 3 && lines[0] == "one" && lines[2] == "two");
        size_t most = FTP_LIST_BUFFER - 1;
        CHECK(lines.size() == 3 && lines[1].size() == ((size_t)len < most ? (size_t)len : most));
    }

    // A transfer that the server calls failed is an error
    lines.clear();
    CHECK(run("one\n", 100, lines, "426 aborted\r\n") < 0);

    printf("%s\n", failures ? "FAILED" : "ftp_list_test: all passed");
    return failures ? 1 : 0;
}
