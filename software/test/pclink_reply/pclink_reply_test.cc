// io/c64/pclink_reply.h: what reaches the C64 when a reply of the PC comes in pieces, cut at any
// place, with a pause there that is longer than any timeout.
#include <stdio.h>
#include <string>
#include "pclink_reply.h"

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { printf("line %d: %s\n", __LINE__, #c); failures++; } } while (0)

typedef std::string Bytes;

struct Link
{
    PCLinkReply reply;
    Bytes waiting, got;
    bool lone; // the C64 found a single byte that is not the last one

    void send(const Bytes &s, bool paused = false)
    {
        got.clear();
        lone = false;
        // the ring is read a few bytes at a time
        for (size_t i = 0; i < s.size(); i += 5) {
            Bytes part = s.substr(i, 5);
            reply.from_c64((const uint8_t *)part.data(), part.size(), paused && !i);
        }
    }
    // One look at what has come, as in Ide64::pclink_serve()
    void step(size_t total, int room, bool waited)
    {
        int n = reply.to_c64((const uint8_t *)waiting.data(), waiting.size(), room, waited);
        CHECK((n >= 0) && (n <= room) && (n <= (int)waiting.size()));
        got += waiting.substr(0, n);
        waiting.erase(0, n);
        if ((got.size() & 1) && (got.size() != total)) {
            lone = true;
        }
    }
    // The reply comes in two pieces, with a long pause in between and behind it
    void receive(const Bytes &s, size_t cut, int room)
    {
        for (int piece = 0; piece < 2; piece++) {
            waiting += piece ? s.substr(cut) : s.substr(0, cut);
            for (size_t i = 0; i <= s.size() / 2 + 2; i++) {
                step(s.size(), room, false);
            }
            step(s.size(), room, true);
            step(s.size(), room, true);
        }
    }
};

static Bytes sectors(int n)
{
    Bytes s("\x80Z");
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < 512; k++) s += (char)(k * 7 + i);
        s += "\x80Z";
    }
    return s;
}

// Every cut, and several sizes of the ring
static void every_cut(const char *what, const Bytes &command, const Bytes &answer)
{
    static const int rooms[] = { 2047, 255, 8, 3 };
    int before = failures;
    for (int r = 0; r < 4; r++) {
        for (size_t cut = 0; cut <= answer.size(); cut++) {
            Link l;
            l.send(command);
            l.receive(answer, cut, rooms[r]);
            CHECK(l.got == answer);
            CHECK(!l.lone);
            if (failures > before) {
                printf("%s: cut at %d, room %d\n", what, (int)cut, rooms[r]);
                return;
            }
        }
    }
}

#define BYTES(s) Bytes(s, sizeof(s) - 1)

int main()
{
    const Bytes open = BYTES("N\x02GAME\0Z"), opened = BYTES("\x80R\x34\x12\0\0Z");
    const Bytes status = BYTES("I\x0F\0Z"), read1 = BYTES("G\x02\0\0\0\x01Z"), write1 = BYTES("P\x02\0\0\0\x01Z");
    const Bytes ok("\x80Z"), failed("\xC6Z");

    every_cut("open", open, opened);
    every_cut("status, odd", status, BYTES("\x05" "00,OKZ"));
    every_cut("status, even", status, BYTES("\x04" "00,OZ"));
    every_cut("status, empty", status, BYTES("\0Z"));
    every_cut("status, long", status, Bytes("\xFF") + Bytes(255, 'x') + "Z");
    every_cut("read", read1, sectors(1));
    every_cut("read, more", read1, sectors(3));
    every_cut("read, refused", read1, failed);
    every_cut("close", BYTES("D\x02\x34\x12\0\0Z"), ok);
    every_cut("old open", BYTES("O\x02GAME\0"), BYTES("\0"));
    every_cut("old close", BYTES("C\x02\0"), BYTES("\x02"));
    every_cut("old read, odd", BYTES("R\x02\x05\0\0"), BYTES("\0\xFA\xFF" "abcde@"));
    every_cut("old read, even", BYTES("R\x02\x04\0\0"), BYTES("\0\xFB\xFF" "abcd@"));
    every_cut("old read, refused", BYTES("R\x02\x04\0\0"), BYTES("\0\0\0\0"));

    // The data of a write begins with any byte, also with one that is a command
    for (int c = 0; c < 256; c++) {
        Bytes data(514, (char)c);
        data[513] = 'Z';
        Link l;
        l.send(write1);
        l.receive(ok, 1, 255);
        CHECK((l.got == ok) && !l.lone);
        l.send(data);
        l.receive(ok, 1, 255);
        CHECK((l.got == ok) && !l.lone);
        l.send(open); // and then comes a command again
        l.receive(opened, 5, 255);
        CHECK((l.got == opened) && !l.lone);

        Link w;
        w.send(BYTES("W\x02\x05\0\0"));
        w.receive(BYTES("\0"), 1, 255);
        CHECK(w.got.size() == 1);
        w.send(data);
        w.receive(BYTES("\0"), 1, 255);
        CHECK(w.got.size() == 1);
        w.send(read1);
        w.receive(sectors(1), 101, 255);
        CHECK((w.got == sectors(1)) && !w.lone);
    }
    // A refused write has no data
    {
        Link l;
        l.send(write1);
        l.receive(failed, 1, 255);
        l.send(open);
        l.receive(opened, 5, 255);
        CHECK((l.got == opened) && !l.lone);
    }
    // A command nobody has answered, a write cut off in its data, and a reply cut off by a reset
    {
        Link l;
        l.send(read1);
        l.send(open, true);
        l.receive(opened, 3, 255);
        CHECK(l.got == opened);
        l.send(write1);
        l.receive(ok, 2, 255);
        l.send(Bytes(100, 'x'));
        l.send(open, true);
        l.receive(opened, 3, 255);
        CHECK(l.got == opened);
        l.send(read1);
        l.receive(sectors(1).substr(0, 100), 50, 255);
        l.send(open);
        l.receive(opened, 3, 255);
        CHECK(l.got == opened);
    }
    // A command that is not known: a single byte goes after a while, and not before
    {
        Link l;
        l.send("?");
        l.waiting = "x";
        l.step(1, 255, false);
        CHECK(l.got.empty());
        l.step(1, 255, true);
        CHECK(l.got == "x");
        l.send("?");
        l.waiting = "xyz";
        l.step(3, 255, false);
        CHECK(l.got == "xy");
        l.step(3, 255, true);
        CHECK(l.got == "xyz");
    }
    printf("pclink_reply: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
