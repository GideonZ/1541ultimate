// io/usb/ax88772_rx.h: every frame arrives once, whole and in order, however the adapter packs
// the frames into bursts and the USB controller cuts those into transfers.
#include <stdio.h>
#include <stdlib.h>
#include <deque>
#include <string>
#include <vector>
#include "ax88772_rx.h"

typedef std::string Bytes;
static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failures++; } } while (0)

struct Stack
{
    std::vector<uint8_t *> all;
    std::deque<uint8_t *> free_list;
    std::vector<Bytes> got;
    bool refuse;
    Ax88772Rx<Stack> rx;

    Stack(int buffers) : refuse(false), rx(this)
    {
        for (int i = 0; i < buffers; i++) {
            all.push_back(new uint8_t[AX_RX_BUFFER]); // exact, for AddressSanitizer
            free_list.push_back(all.back());
        }
    }
    ~Stack() { for (size_t i = 0; i < all.size(); i++) delete[] all[i]; }

    uint8_t *ax_get_buffer(void)
    {
        if (free_list.empty()) return NULL;
        uint8_t *b = free_list.front();
        free_list.pop_front();
        return b;
    }
    bool ax_frame(uint8_t *buffer, int length)
    {
        if (refuse) return false;
        got.push_back(Bytes((char *)buffer + AX_RX_HEADER, length));
        free_list.push_back(buffer); // the stack is done with it at once
        return true;
    }
    void transfer(const Bytes &data)
    {
        uint8_t *b = ax_get_buffer();
        CHECK(b != NULL);
        if (!b) return;
        memcpy(b, data.data(), data.size());
        if (!rx.transfer(b, data.size())) free_list.push_back(b);
    }
    // The controller ends a transfer after 1536 bytes, or with a packet of less than 512
    void burst(const Bytes &data)
    {
        for (size_t i = 0; i < data.size(); i += AX_RX_BUFFER) transfer(data.substr(i, AX_RX_BUFFER));
    }
};

static Bytes frame(int length, int seed)
{
    Bytes f;
    for (int i = 0; i < length; i++) f += (char)(i * 5 + seed + (i >> 8));
    return f;
}

static Bytes packed(const Bytes &f)
{
    Bytes p;
    int n = f.size();
    p += (char)n; p += (char)(n >> 8); p += (char)~n; p += (char)~(n >> 8);
    p += f;
    if (n & 1) p += '\0';
    return p;
}

int main()
{
    // One frame in each transfer: no copy, so one buffer is enough
    {
        Stack s(1);
        std::vector<Bytes> sent;
        for (int n = AX_RX_MIN_FRAME; n <= 1518; n++) {
            sent.push_back(frame(n, n));
            s.burst(packed(sent.back()));
        }
        CHECK(s.got == sent && !s.rx.errors);
    }
    // Two full frames right behind each other: the second goes on in the next transfer
    {
        Stack s(3);
        std::vector<Bytes> sent;
        sent.push_back(frame(1514, 1)); sent.push_back(frame(1514, 2)); sent.push_back(frame(60, 3));
        s.burst(packed(sent[0]) + packed(sent[1]) + packed(sent[2]));
        CHECK(s.got == sent && !s.rx.errors);
    }
    // Any mix of frames, in bursts that end anywhere
    srand(1);
    for (int round = 0; round < 300; round++) {
        Stack s(4);
        std::vector<Bytes> sent;
        Bytes stream;
        int frames = 1 + rand() % 40;
        for (int i = 0; i < frames; i++) {
            int kind = rand() % 4;
            int n = (kind == 0) ? 1514 : (kind == 1) ? 60 : AX_RX_MIN_FRAME + rand() % 1505;
            sent.push_back(frame(n, rand()));
            stream += packed(sent.back());
        }
        for (size_t i = 0; i < stream.size(); ) {
            size_t n = (round & 1) ? 2048 : 2 * (1 + rand() % 1024);
            s.burst(stream.substr(i, n));
            i += n;
        }
        CHECK(s.got == sent && !s.rx.errors);
        CHECK(s.free_list.size() + 1 >= s.all.size()); // at most one is kept for the next frame
    }
    // Rubbish, and a frame of which the end never came: the next good transfer is taken again
    {
        Stack s(3);
        Bytes good = frame(100, 7);
        s.burst(Bytes(1000, '\x55'));
        CHECK(s.rx.errors == 1);
        s.burst(packed(good));
        CHECK(s.got.size() == 1 && s.got[0] == good);
        s.burst(packed(Bytes(2000, 'x'))); // too long for a buffer
        s.burst(packed(good));
        CHECK(s.got.size() == 2);
        s.burst(packed(frame(1514, 1)).substr(0, 700));
        for (int i = 0; i < 20; i++) s.burst(packed(good));
        CHECK(s.got.size() > 10 && s.got.back() == good);
        s.burst(packed(frame(1514, 1)).substr(0, 700));
        s.rx.reset(); // the link went down and up
        size_t n = s.got.size();
        s.burst(packed(good));
        CHECK(s.got.size() == n + 1 && s.got.back() == good);
        CHECK(s.free_list.size() + 1 >= s.all.size());
    }
    // The stack takes nothing, or there is no buffer: frames are lost, and later ones arrive
    {
        Stack s(2);
        s.refuse = true;
        for (int i = 0; i < 10; i++) s.burst(packed(frame(1514, i)) + packed(frame(1514, i)));
        s.refuse = false;
        CHECK(s.got.empty() && !s.rx.errors);
        s.burst(packed(frame(1514, 1)) + packed(frame(200, 2)));
        CHECK(s.got.size() == 2 && s.got[1] == frame(200, 2));
        Stack one(1);
        one.burst(packed(frame(1514, 1)) + packed(frame(200, 2)));
        CHECK(one.got.empty() && !one.rx.errors);
        one.burst(packed(frame(300, 3)));
        CHECK(one.got.size() == 1 && one.got[0] == frame(300, 3));
    }
    printf("ax88772_rx: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
