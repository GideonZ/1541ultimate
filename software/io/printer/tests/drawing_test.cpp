/*
 * Host test of the 1520 plotter with two whole drawings, in both modes:
 *
 *   drawings/edge_cases.txt   the edges of the paper, dots, dashes, all characters in every size, wrong
 *                             commands and pauses. In standard mode it was compared with the plotter's
 *                             own ROM in an emulator: nowhere more than one step apart. A dot is a
 *                             line without a length: the ROM does not put the pen down for it.
 *   drawings/tyyne.plt        a cat, for size: 19,728 commands. Drawn by U64 Elite and U64 Elite-II as well.
 *
 * The same commands always give the same file, so its length and CRC are compared. After a wanted change
 * of the output: look at the files that this test leaves in build/, then put the new values in below.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "plotter_1520.h"

static int failures = 0, checks = 0;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

struct Command {
    int channel;                /* -1: a pause */
    std::string bytes;
    Command(int c, const std::string &b) : channel(c), bytes(b) { }
};
typedef std::vector<Command> Drawing;

struct Line {
    int colour, x0, y0, x1, y1; /* tenths of a step */
    bool operator==(const Line &o) const
    {
        return colour == o.colour && x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1;
    }
};
typedef std::vector<Line> Lines;

struct FilePlotter : Plotter1520 {
    std::string file;
    int pages;
    FilePlotter() : pages(0) { }
    bool file_do_open(bool new_page)
    {
        if (new_page) { pages++; file.clear(); }
        return true;
    }
    bool file_do_write(uint32_t pos, const char *data, int length)
    {
        if (file.size() < pos + length) file.resize(pos + length, '?');
        file.replace(pos, length, data, length);
        return true;
    }
    void file_do_close(void) { }
};

/* pause: the file is also completed after each so many commands, 0: only where the drawing says so */
static std::string plot(const Drawing &d, bool realistic, int pause)
{
    FilePlotter p;
    p.set_realistic(realistic);
    for (size_t i = 0; i < d.size(); i++) {
        if (d[i].channel < 0) {
            p.finish();
            continue;
        }
        p.listen(-1);
        p.listen(d[i].channel);
        for (size_t k = 0; k < d[i].bytes.size(); k++) p.data((uint8_t) d[i].bytes[k]);
        p.eoi();
        if (pause && !(i % pause)) p.finish();
    }
    p.eject();
    CHECK(p.pages == 1);
    return p.file;
}

static uint32_t crc32(const std::string &s)
{
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < s.size(); i++) {
        crc ^= (uint8_t) s[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ ((crc & 1) ? 0xEDB88320 : 0);
    }
    return ~crc;
}

static std::string read_file(const char *name)
{
    std::string s;
    FILE *f = fopen(name, "rb");
    if (!f) {
        printf("cannot read %s\n", name);
        exit(1);
    }
    int c;
    while ((c = fgetc(f)) != EOF) s += (char) c;
    fclose(f);
    return s;
}

static Drawing read_edge_cases(void)
{
    Drawing d;
    std::string s = read_file("drawings/edge_cases.txt");
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('\n', at);
        if (end == std::string::npos) end = s.size();
        std::string line = s.substr(at, end - at), bytes;
        at = end + 1;
        if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);  /* a Windows checkout */
        if (line.empty() || line[0] == '#') continue;
        if (line == "pause") {
            d.push_back(Command(-1, ""));
            continue;
        }
        for (size_t i = 2; i < line.size(); i++) {
            if (line[i] != '\\') {
                bytes += line[i];
            } else if (line[i + 1] == 'r') {
                bytes += '\r';
                i++;
            } else {
                bytes += (char) strtol(line.substr(i + 1, 2).c_str(), NULL, 16);
                i += 2;
            }
        }
        d.push_back(Command(line[0] - '0', bytes));
    }
    return d;
}

/* The codes: 0 the end, 1-4 a pen, 5 and 8 a short move, 6 a short line, 7 and 10 a move to a place, from 16
 * on a line of less than 8 steps. (8 and 10 are moves that the C64 program leaves out on its screen.)
 * Also gives the lines that this should draw. */
static Drawing read_tyyne(Lines &lines)
{
    Drawing d;
    std::string s = read_file("drawings/tyyne.plt");
    const uint8_t *b = (const uint8_t *) s.data(), *end = b + s.size();
    int x = 0, y = 0, colour = 0;
    const int feed = 20;        /* of the reset, in steps */
    char text[32];

    d.push_back(Command(7, "\r"));
    while ((b < end) && *b) {
        int code = *b++, x0 = x, y0 = y;
        if (code <= 4) {
            colour = code - 1;
            sprintf(text, "%d\r", colour);
            d.push_back(Command(2, text));
            continue;
        }
        if ((code == 7) || (code == 10)) {
            x = b[0] | b[1] << 8;
            y = b[2] | b[3] << 8;
            b += 4;
        } else if (code < 16) {
            x += (int8_t) b[0];
            y += (int8_t) b[1];
            b += 2;
        } else {
            x += (code >> 4) - 8;
            y += (code & 15) - 8;
        }
        bool line = (code >= 16) || (code == 6);
        sprintf(text, "%c,%d,%d\r", line ? 'D' : 'M', x, -y);
        d.push_back(Command(1, text));
        if (line && ((x != x0) || (y != y0))) {
            Line l = { colour, x0 * 10, (y0 + feed) * 10, x * 10, (y + feed) * 10 };
            lines.push_back(l);
        }
    }
    return d;
}

/* The next number, in tenths of a step */
static int tenths(const char *&s)
{
    char *e;
    int v = (int) (strtod(s, &e) * 10.0 + ((*s == '-' || (*s == ' ' && s[1] == '-')) ? -0.5 : 0.5));
    s = e;
    return v;
}

/* The lines in a file */
static Lines lines_of(const std::string &file)
{
    static const char *const colours[4] = { "#000", "#00c", "#080", "#d00" };
    static const char start[] = "<path stroke=\"";
    Lines lines;
    size_t at = 0;
    while ((at = file.find(start, at)) != std::string::npos) {
        at += strlen(start);
        int colour = 0, x0 = 0, y0 = 0;
        while ((colour < 4) && file.compare(at, 4, colours[colour])) colour++;
        const char *s = file.c_str() + at + 9;      /* behind the colour and d= */
        while ((*s == 'M') || (*s == 'L')) {
            char c = *s++;
            int x = tenths(s), y = tenths(s);
            if (c == 'L') {
                Line l = { colour, x0, y0, x, y };
                lines.push_back(l);
            }
            x0 = x;
            y0 = y;
        }
        CHECK(!strncmp(s, "\"/>\n", 4));
    }
    return lines;
}

static void check_file(const char *name, const std::string &file, size_t size, uint32_t crc)
{
    char path[64];
    sprintf(path, "build/%s.svg", name);
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(file.data(), 1, file.size(), f);
        fclose(f);
    }
    bool same = (file.size() == size) && (crc32(file) == crc);
    CHECK(same);
    if (!same) {
        printf("  %s: %u bytes, crc 0x%08X, expected %u and 0x%08X\n", path, (unsigned) file.size(),
               (unsigned) crc32(file), (unsigned) size, (unsigned) crc);
    }
}

int main()
{
    Drawing edge = read_edge_cases();
    check_file("edge_cases", plot(edge, false, 0), 45426, 0xC25B4AF0);
    check_file("edge_cases-realistic", plot(edge, true, 0), 80398, 0x56068336);

    Lines wanted;
    Drawing tyyne = read_tyyne(wanted);
    CHECK(tyyne.size() == 19728);
    std::string file = plot(tyyne, false, 0);
    check_file("tyyne", file, 155469, 0xD1C82C98);
    check_file("tyyne-realistic", plot(tyyne, true, 0), 408719, 0x3BAB8629);
    CHECK(lines_of(file) == wanted);

    /* the file is completed again and again: more and shorter paths, but the same lines */
    static const int pauses[] = { 1, 7, 100 };
    for (int i = 0; i < 3; i++) {
        CHECK(lines_of(plot(tyyne, false, pauses[i])) == wanted);
        CHECK(lines_of(plot(edge, false, pauses[i])) == lines_of(plot(edge, false, 0)));
    }
    printf("drawings: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
