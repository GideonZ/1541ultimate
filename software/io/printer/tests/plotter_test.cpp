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
    bool is_open, full;
    TestPlotter() : pages(0), opens(0), is_open(false), full(false) { }
    bool file_do_open(bool new_page)
    {
        opens++;
        if (new_page) { pages++; file.clear(); }
        is_open = true;
        return true;
    }
    bool file_do_write(uint32_t pos, const char *data, int length)
    {
        if (full) return false;
        if (file.size() < pos + length) file.resize(pos + length, '?');
        file.replace(pos, length, data, length);
        return true;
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
    printf("plotter: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
