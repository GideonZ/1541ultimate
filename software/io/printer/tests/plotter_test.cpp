/*
 * Host test of the 1520 plotter: what it writes into the SVG file for each channel. The strokes
 * themselves were compared with the plotter's own ROM in an emulator; the values here are from that.
 */
#include <stdio.h>
#include <string.h>
#include <string>
#include "plotter_1520.h"

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct TestPlotter : Plotter1520 {
    std::string file;
    int pages, opens;
    bool is_open, full, deleted;
    size_t limit;           /* the room on the disk: what fits of a write is written */
    TestPlotter() : pages(0), opens(0), is_open(false), full(false), deleted(false), limit((size_t) -1) { }
    bool file_do_open(bool new_page)
    {
        if (!new_page && deleted) return false;
        opens++;
        if (new_page) { pages++; file.clear(); deleted = false; }
        is_open = true;
        return true;
    }
    bool file_do_write(uint32_t pos, const char *data, int length)
    {
        if (full) return false;
        if (pos + length > limit) {
            if (pos < limit) write_at(pos, data, limit - pos);
            return false;
        }
        write_at(pos, data, length);
        return true;
    }
    void write_at(uint32_t pos, const char *data, int length)
    {
        if (file.size() < pos + length) file.resize(pos + length, '?');
        file.replace(pos, length, data, length);
    }
    void file_do_close(void) { is_open = false; }

    void send(int channel, const char *s)
    {
        listen(-1);
        listen(channel);
        while (*s) data((uint8_t) *s++);
        eoi();
    }
    /* the paths, without the header and the end */
    std::string paths(void)
    {
        finish();
        size_t end = file.find("</g>\n</svg>\n");
        CHECK(end != std::string::npos && end + 12 == file.size());
        return file.substr(PLOTTER_HEADER_SIZE, end - PLOTTER_HEADER_SIZE);
    }
};

#define BLACK "<path stroke=\"#000\" d=\""
#define END   "\"/>\n"

int main()
{
    {   /* the commands of channel 1, and a file that goes on after it was complete */
        TestPlotter p;
        p.send(1, "M,100,50\r");
        CHECK(p.pages == 0);
        p.send(1, "D,200,50\r");
        p.send(1, "I\r");
        p.send(1, "J,10,-20\r");
        CHECK(p.is_open);
        CHECK(p.paths() == BLACK "M100 -50L200 -50L210 -30" END);
        CHECK(!p.is_open && !p.busy());
        CHECK(p.file.compare(0, 5, "<svg ") == 0);
        CHECK(p.file.find("height=\"14.0mm\" viewBox=\"-45 -75 570 70\"") != std::string::npos);
        p.send(1, "H\r");
        p.send(2, "3\r");
        p.send(1, "D,0,0\r");
        CHECK(p.paths() == BLACK "M100 -50L200 -50L210 -30" END "<path stroke=\"#d00\" d=\"M200 -50L0 0" END);
        CHECK(p.pages == 1 && p.opens == 2);
        p.eject();
        p.send(1, "D,5,5\r");
        p.finish();
        CHECK(p.pages == 2);
    }
    {   /* numbers: three digits, no exponents, what is missing is 0; one command in a transmission */
        TestPlotter p;
        p.send(1, "D 1234 7.9\r");
        p.send(1, "D 1E2 5\r");
        p.send(1, "D9");
        p.send(1, "D 1 2 M 100 100\r");
        CHECK(p.paths() == BLACK "M0 0L123 -7L0 -5L9 0L1 -2" END);
    }
    {   /* a command that is cut off by the next bus command is not done */
        TestPlotter p;
        p.listen(1);
        p.data('D'); p.data('9');
        p.listen(-1);
        p.eoi();
        p.data('D');
        CHECK(!p.busy());
    }
    {   /* the edge of the paper: the pen goes up there, and the way back starts at the edge */
        TestPlotter p;
        p.send(1, "D,600,0\r");
        p.send(1, "D,400,0\r");
        p.send(1, "D,300,0\r");
        CHECK(p.paths() == BLACK "M0 0L479 0" "M400 0L300 0" END);
    }
    {   /* dashes, that go on in the next line */
        TestPlotter p;
        p.send(5, "4\r");
        p.send(1, "D,10,0\r");
        p.send(1, "D,20,0\r");
        CHECK(p.paths() == BLACK "M0 0L4 0M8 0L10 0M14 0L18 0" END);
    }
    {   /* text: size, turned, and the next line */
        TestPlotter p;
        p.send(3, "0\r");
        p.send(0, "L\r");
        p.send(0, "L");
        p.send(4, "1\r");
        p.send(0, "L");
        CHECK(p.paths() == BLACK "M0 -7L0 -1L4 -1M0 3L0 9L4 9M13 3L7 3L7 7" END);
    }
    {   /* a full disk: no more writes, and the next page tries again */
        TestPlotter p;
        p.full = true;
        p.send(1, "D,10,0\r");
        p.finish();
        p.send(1, "D,20,0\r");
        CHECK(!p.is_open);
        p.full = false;
        p.eject();
        p.send(1, "D,30,0\r");
        CHECK(p.paths() == BLACK "M20 0L30 0" END);
        CHECK(p.pages == 2);
    }
    {   /* the disk gets full while a drawing goes on: what was complete stays, and the file is whole */
        for (int more = 0; more < 5000; more += (more < 40) ? 1 : 37) {
            TestPlotter p;
            p.send(1, "D,100,0\r");
            std::string first = p.paths();
            p.limit = p.file.size() + more;
            int fitted = 0;
            for (int i = 0; i < 600; i++) {
                char s[24];
                if (!(i % 50)) { sprintf(s, "%d\r", i / 50); p.send(2, s); }
                sprintf(s, "D,%d,%d\r", 100 + i % 300, -i);
                p.send(1, s);
                if (i % 100 == 99) p.finish();
            }
            p.eject();
            std::string f = p.file;
            size_t end = f.find("</g>\n</svg>\n");
            bool whole = (f.size() <= p.limit) && (f.compare(0, 5, "<svg ") == 0) && (end != std::string::npos) &&
                         (f.find_first_not_of(" \n", end + 12) == std::string::npos);
            bool kept = f.compare(PLOTTER_HEADER_SIZE, first.size(), first) == 0;
            /* nothing but complete paths in between */
            size_t at = PLOTTER_HEADER_SIZE;
            while (whole && (at < end)) {
                size_t next = f.find("\"/>\n", at);
                whole = (f.compare(at, 14, "<path stroke=\"") == 0) && (next < end) &&
                        (f.find_first_not_of("ML-. 0123456789", at + 23) == next);
                at = next + 4;
                fitted++;
            }
            CHECK(whole && kept);
            CHECK((more < 2500) || (fitted > 1));       /* and what still fitted is there as well */
            if (!whole || !kept) { printf("  with room for %d more bytes\n", more); break; }
        }
    }
    {   /* somebody deletes the finished file: the next line starts a new one */
        TestPlotter p;
        p.send(1, "D,10,0\r");
        p.finish();
        p.deleted = true;
        p.send(1, "D,20,5\r");
        CHECK(p.pages == 2);
        CHECK(p.paths() == BLACK "M10 0L20 -5" END);
    }
    {   /* a disk with room for an empty drawing only */
        TestPlotter p;
        p.limit = PLOTTER_HEADER_SIZE + 30;
        p.send(1, "D,100,0\r");
        p.finish();
        CHECK(!p.is_open && p.file.compare(0, 5, "<svg ") == 0);
        CHECK(p.file.compare(PLOTTER_HEADER_SIZE, 12, "</g>\n</svg>\n") == 0);
        CHECK(p.file.find_first_not_of(' ', PLOTTER_HEADER_SIZE + 12) == std::string::npos);
    }
    printf("plotter: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
