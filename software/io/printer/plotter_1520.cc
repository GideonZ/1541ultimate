/*
 * Commodore 1520 plotter, drawn into an SVG file. See plotter_1520.h.
 *
 * This file is free software: GNU General Public License, version 3 or later.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "plotter_1520.h"

#define CR          0x0D
#define LF          0x0A
#define SHIFT_CR    0x8D
#define PI_CODE     0xFF
#define PI_CHAR     0xDE

#define LINE_HEIGHT 10
#define CHAR_WIDTH  6
#define CHAR_TOP    7

/* The mechanism, in tenths of a step. Estimated from the scans in the 1520 manual. */
#define CARRIAGE_SLACK  4
#define WOBBLE          1
#define STRAIGHT_MAX    8       /* steps, before a straight line wobbles again */
#define LONG_TRAVEL     30      /* steps: after this, the pen reaches the paper late */

#define PATH_MAX_LENGTH 8000    /* some viewers are slow with one very long path */

/* The strokes of the letters: the digits are steps in the directions of the numeric keypad
 * (8 is up, 6 is right, 9 is up and right), 'd' puts the pen down, 'u' lifts it. */
static const char *const glyphs[96] = {
    /* space to ? */
    "",
    "96d8624u88d8888622224",
    "9888888d2u96d2",
    "98d8888u66d2222u9d4444u88d6666",
    "98d6697447966u7d222222",
    "88d9999u444d4268u332d6248",
    "9666d777789321123699",
    "88899d88",
    "966d47888896",
    "96d69888874",
    "88d9999u4444d3333u7788d2222",
    "99d8888u11d6666",
    "66d98426",
    "8888d6666",
    "96d8624",
    "8d99999",
    "88d99997441222236698888",
    "988888d9222222u4d66",
    "888888d9663211116666",
    "888888d9663214u6d321447",
    "9996d44448999222222",
    "88d3669887444886666",
    "8888d966322144788889663",
    "8d9999884444",
    "8889d789663213214478966",
    "88d36698888744123669",
    "89d8624u888d8624",
    "9d98426u888d8426",
    "9666d777999",
    "988d666u774d666",
    "9d999777",
    "888888d96632142u2d2",
    /* upper case, @ to left arrow */
    "999d88442226698874412223666",
    "8d888899332222u888d4444",
    "8d888888666321444u666d321444",
    "9966d144788889663",
    "8d888888666322221444",
    "9666d44448888886666u122d444",
    "8d8888886666u1114d666",
    "999988d74412222366688844",
    "8d888888u6666d222222u7774d6666",
    "9d66u4d888888u4d66",
    "88d36988888",
    "8d888888u6666d1111u9d333",
    "8888888d2222226666",
    "8d888888332899222222",
    "8d888888u2d3333u88888d222222",
    "88d8888966322221447",
    "8d888888666321444",
    "998d33u4d4478888966322221",
    "8d888888666321444u6d333",
    "88d36698744789663",
    "96d888888u44d6666",
    "8888888d22222366988888",
    "8888888d222233998888",
    "8888888d22222299u8d233888888",
    "8d899998u4444d233332",
    "69d888998u4444d233",
    "8888888d66662111126666",
    "69d4488888866",
    "999998d4122214793366u777d66",
    "9d6688888844",
    "69d8888811u99d33",
    "99d7799u11d66666",
    /* lower case and graphics */
    "8888d6666666",
    "996d1478963u774d663223",
    "8888888d22222266988744",
    "996d14788963",
    "99988d44122366888888",
    "888d666874122366",
    "96d8888886u112d66",
    "8d3698887412369",
    "8d888888u22d663222",
    "69d888u8d8",
    "8d369888u8d8",
    "669d77u7888d222222u8d999",
    "8888889d2222226",
    "8d8888u2d93222u888d93222",
    "8d88882963222",
    "88d8896322147",
    "88d669874422222",
    "6666d4888884412366",
    "88888d3222u888d96",
    "88d369747963",
    "88888d66u78d2222226",
    "88888d22226668888",
    "88888d22339988",
    "88888d222398239888",
    "8d9999u4444d3333",
    "88888d233u998d21111",
    "88888d666611116666",
    "666d8888888",
    "d6666666",
    "8d999333444444",
    "888d966222u44d888669",
    "8d8888886666622222244444",
};
static const char underline[] = "d6666666";

static const int8_t step_x[10] = { 0, -1, 0, 1, -1, 0, 1, -1, 0, 1 };
static const int8_t step_y[10] = { 0, -1, -1, -1, 0, 0, 0, 1, 1, 1 };

static const char *const colours[4] = { "#000", "#00c", "#080", "#d00" };

Plotter1520 :: Plotter1520()
{
    realistic = false;
    travel = slack = 0;
    wobble = 1;
    buffered = 0;
    file_pos = 0;
    page_started = file_open = path_open = write_error = path_open_saved = false;
    path_colour = path_length = 0;
    last_x = last_y = 0;
    top = bottom = 0;
    paper_y = 0;
    channel = -1;
    reset();
    paper_y = 0;
}

/*********************************************************************/
/* The bus                                                           */
/*********************************************************************/
void Plotter1520 :: reset(void)
{
    /* The real one also draws a square with each pen: that is left out */
    x = y = origin_x = origin_y = 0;
    paper_x = 0;
    paper_y -= 2 * LINE_HEIGHT;
    colour = dash = 0;
    size = 1;
    rotated = lower_case = quoted = pen_down = false;
    stage = 0;
}

void Plotter1520 :: listen(int secondary)
{
    channel = secondary;
    stage = (secondary >= 2) ? 1 : 0;
    number_start();
}

/* The plotter takes one command in each transmission, and ignores what follows it */
void Plotter1520 :: data(uint8_t b)
{
    if (channel == 0) {
        text(b);
    } else if (channel > 0) {
        if (stage > 0) {
            if (number_feed(b)) {
                number_done();
            }
        } else if (stage == 0) {
            command = b;
            stage = -1;
            switch (b) {
            case 'I':               /* the ROM also takes the low byte of x for a command here: not copied */
                origin_x = x;
                origin_y = y;
                break;
            case 'H':
                move(origin_x, origin_y, false);
                break;
            case 'M': case 'R': case 'D': case 'J':
                stage = 1;
                break;
            }
        }
    }
}

void Plotter1520 :: eoi(void)
{
    while ((channel > 0) && (stage > 0)) {
        number_done();              /* the numbers that are missing are 0 */
    }
}

void Plotter1520 :: number_start(void)
{
    num_value = num_digits = 0;
    num_negative = num_tail = false;
}

/* True at the end of the number. Only three digits count, and a number with an exponent is 0. */
bool Plotter1520 :: number_feed(uint8_t b)
{
    bool digit = (b >= '0') && (b <= '9');

    if (b == CR) {
        return true;
    }
    if (!num_tail && digit) {
        num_value = num_value * 10 + (b - '0');
        num_tail = (++num_digits == 3);
        return false;
    }
    if (!num_tail && !num_digits) { /* before the number */
        if (b == '-') {
            num_negative = true;
        } else if (b == '.') {
            num_tail = true;
        }
        return false;
    }
    num_tail = true;
    if (b == 'E') {
        num_value = 0;
    }
    return (b == ' ') || (b == ',');
}

void Plotter1520 :: number_done(void)
{
    int value = num_negative ? -num_value : num_value;
    number_start();

    if (channel == 1) {
        if (stage == 1) {
            first_number = value;
            stage = 2;
            return;
        }
        stage = -1;
        bool pen = (command == 'D') || (command == 'J');
        if ((command == 'M') || (command == 'D')) {
            move(first_number, value, pen);
        } else {
            move(origin_x + first_number, origin_y + value, pen);
        }
        return;
    }

    stage = -1;
    switch (channel) {
    case 2:
        if (colour != (value & 3)) {
            travel = LONG_TRAVEL;   /* the pens are changed at the left edge */
            colour = value & 3;
            pen_down = false;
        }
        break;
    case 3:
        size = value & 3;
        break;
    case 4:
        rotated = (value & 0xFF) != 0;
        break;
    case 5:
        dash = value & 15;
        break;
    case 6:
        lower_case = (value & 1) != 0;
        break;
    case 7:
        reset();
        stage = -1;
        break;
    }
}

/*********************************************************************/
/* Text                                                              */
/*********************************************************************/
void Plotter1520 :: carriage_return(void)
{
    move(0, y, false);
    y = LINE_HEIGHT << size;        /* the next line is the new origin */
    move(0, 0, false);
    origin_x = origin_y = 0;
}

void Plotter1520 :: text(uint8_t b)
{
    if ((b == CR) || (b == LF)) {
        carriage_return();
        quoted = false;
        return;
    }
    if (b == SHIFT_CR) {
        move(0, y, false);
        return;
    }
    if (b == PI_CODE) {
        b = PI_CHAR;
    }
    if (b == '"') {
        quoted = !quoted;
    }
    if (lower_case) {
        b ^= 0x80;
    }

    int c = b & 0x7F;
    bool control = (c < 0x20);
    if (control) {
        if (!quoted) {
            return;
        }
        c += 0x40;                  /* in quotes: the letter, underlined */
    }
    c -= 0x20;
    if (c >= 64) {
        return;
    }
    if ((c >= 32) && (b & 0x80)) {
        c += 32;
    }
    if ((x < 0) || (x >= PLOTTER_WIDTH)) {
        carriage_return();
    }
    draw_char(glyphs[c]);
    if (control) {
        move(origin_x, origin_y, false);
        draw_char(underline);
    }
}

void Plotter1520 :: draw_char(const char *strokes)
{
    int cx = 0, cy = 0;             /* in the grid of the letter */
    bool pen = false;

    origin_x = x;
    origin_y = y;
    while (*strokes) {
        char c = *strokes++;
        bool line = pen;
        if ((c == 'd') || (c == 'u')) {
            pen = (c == 'd');
            if (!pen) {
                continue;
            }
            line = false;           /* go to where the line starts */
        } else {
            cx += step_x[c - '0'];
            cy += step_y[c - '0'];
            if (!pen || (*strokes == c)) {
                continue;           /* steps in the same direction are one line */
            }
        }
        int px = rotated ? cy : cx;
        int py = rotated ? CHAR_TOP - cx : cy;
        move(origin_x + px * (1 << size), origin_y + py * (1 << size), line);
    }
    move(origin_x + (CHAR_WIDTH << size), origin_y, false);
}

/*********************************************************************/
/* The pen                                                           */
/*********************************************************************/
static inline bool off_paper_x(int v)
{
    return (v < 0) || (v >= PLOTTER_WIDTH);
}

static inline bool off_paper_y(int v)
{
    return (v <= -PLOTTER_HEIGHT) || (v >= PLOTTER_HEIGHT);
}

void Plotter1520 :: move(int to_x, int to_y, bool pen)
{
    int left_x = abs(to_x - x);
    int left_y = abs(to_y - y);
    int steps = (left_x > left_y) ? left_x : left_y;
    int from_x = paper_x, from_y = paper_y;

    if (!steps) {
        return;
    }
    if (!pen) {
        travel += steps;
    }
    if (!off_paper_x(x) && !off_paper_y(y) && !off_paper_x(to_x) && !off_paper_y(to_y)) {
        paper_x += to_x - x;
        paper_y += to_y - y;
        x = to_x;
        y = to_y;
        if (pen) {
            draw(from_x, from_y, paper_x, paper_y, steps);
        } else {
            pen_down = false;
        }
        return;
    }

    /* Over the edge: step by step, as the ROM does it. A motor stops at the edge, and the pen
     * goes up there for the rest of the line. */
    int longer = steps;
    int shorter = left_x + left_y - steps;
    int accu = longer >> 1;
    bool x_longer = (left_x > left_y);
    int sign_x = (to_x < x) ? -1 : 1;
    int sign_y = (to_y < y) ? -1 : 1;
    bool on_paper = true;
    int drawn = 0, end_x = from_x, end_y = from_y;

    while (left_x || left_y) {
        bool dx = (left_x != 0), dy = (left_y != 0);
        if (dx && dy) {
            accu -= shorter;
            if (accu < 0) {
                accu += longer;
            } else if (x_longer) {
                dy = false;
            } else {
                dx = false;
            }
        }
        if (dy && (sign_y > 0)) {
            y++;
        }
        if (off_paper_y(y)) {
            on_paper = false;
        } else if (dy) {
            paper_y += sign_y;
        }
        if (dy && (sign_y < 0)) {
            y--;
        }
        if (dx && (sign_x > 0)) {
            x++;
        }
        if (off_paper_x(x)) {
            on_paper = false;
        } else if (dx) {
            paper_x += sign_x;
        }
        if (dx && (sign_x < 0)) {
            x--;
        }
        left_x -= dx;
        left_y -= dy;
        if (on_paper) {
            drawn++;
            end_x = paper_x;
            end_y = paper_y;
        }
    }
    if (pen && drawn) {
        draw(from_x, from_y, end_x, end_y, drawn);
    }
    if (!pen || !on_paper) {
        pen_down = false;
    }
}

/* A dashed line goes on where the last one stopped: a pen that is down is lifted first */
void Plotter1520 :: draw(int x0, int y0, int x1, int y1, int steps)
{
    if (realistic) {
        draw_steps(x0, y0, x1, y1);
        return;
    }
    if (!dash) {
        pen_down = true;
        svg_line(x0 * 10, y0 * 10, x1 * 10, y1 * 10);
        return;
    }
    int dx = (x1 - x0) * 10;
    int dy = (y1 - y0) * 10;
    for (int i = 0; i < steps; i += dash) {
        pen_down = !pen_down;
        if (pen_down) {
            int end = (i + dash > steps) ? steps : i + dash;
            svg_line(x0 * 10 + dx * i / steps, y0 * 10 + dy * i / steps,
                     x0 * 10 + dx * end / steps, y0 * 10 + dy * end / steps);
        }
    }
}

void Plotter1520 :: set_realistic(bool on)
{
    if (on != realistic) {
        eject();
        realistic = on;
    }
}

/* Not really random: it starts again with each new file */
int Plotter1520 :: shake(void)
{
    wobble = wobble * 1103515245 + 12345;
    return (int)((wobble >> 16) % (2 * WOBBLE + 1)) - WOBBLE;
}

/* Each step of the two motors, in the order of the ROM */
void Plotter1520 :: draw_steps(int x0, int y0, int x1, int y1)
{
    int left_x = abs(x1 - x0), left_y = abs(y1 - y0);
    int sign_x = (x1 < x0) ? -1 : 1, sign_y = (y1 < y0) ? -1 : 1;
    bool x_longer = (left_x > left_y);
    int longer = x_longer ? left_x : left_y;
    int shorter = left_x + left_y - longer;
    int accu = longer >> 1;
    int late = (!pen_down && (travel >= LONG_TRAVEL)) ? 2 + shake() : 0;
    int px = x0 * 10 + slack, py = y0 * 10;     /* the end of the last line */
    int run = 0, run_x = 0, run_y = 0;          /* steps in the same direction */
    bool ink = dash ? !pen_down : true;

    if (late >= longer) {
        late = longer - 1;
    }
    for (int i = 0; i < longer; i++) {
        bool both = false;
        accu -= shorter;
        if (accu < 0) {
            accu += longer;
            both = true;
        }
        int dx = (x_longer || both) ? sign_x : 0;
        int dy = (!x_longer || both) ? sign_y : 0;
        bool turn = dash && i && !(i % dash);
        if (run && (turn || (dx != run_x) || (dy != run_y) || (run >= STRAIGHT_MAX) || (i == late))) {
            int nx = x0 * 10 + slack + shake(), ny = y0 * 10 + shake();
            if (ink && (i > late)) {
                svg_line(px, py, nx, ny);
            }
            px = nx;
            py = ny;
            run = 0;
        }
        if (turn) {
            ink = !ink;
        }
        if (dx) {                   /* the carriage follows after the slack */
            slack = (dx > 0) ? 0 : CARRIAGE_SLACK;
        }
        x0 += dx;
        y0 += dy;
        run_x = dx;
        run_y = dy;
        run++;
    }
    if (ink) {
        svg_line(px, py, x0 * 10 + slack, y0 * 10);
    }
    pen_down = ink;
    travel = 0;
}

/*********************************************************************/
/* The SVG file                                                      */
/*********************************************************************/
/*
 * One SVG unit is one step. The header has a fixed length and is written again when the file is
 * finished, as only then the height is known. A finished file can still go on: the next lines
 * are written over its last line.
 *
 * Each write ends with what completes the file, and the next one starts on top of that. So when the
 * disk is full, there is always room to complete the file again as it was before the failed write.
 */
static const char path_end[] = "\"/>\n";
static const char svg_end[] = "</g>\n</svg>\n";

/* In tenths of a step; y goes up here, and down in the file */
void Plotter1520 :: svg_line(int x0, int y0, int x1, int y1)
{
    if (write_error) {
        return;
    }
    if (!file_open) {
        bool opened = page_started && file_do_open(false);
        if (!opened) {              /* a new page, also when the file is not there any more */
            page_started = false;
            opened = file_do_open(true);
        }
        if (!opened) {
            write_error = true;     /* until the page is ejected */
            return;
        }
        file_open = true;
        if (!page_started) {
            page_started = true;
            file_pos = PLOTTER_HEADER_SIZE;
            buffered = 0;
            path_open_saved = false;
            top = (y0 > y1) ? y0 : y1;
            bottom = (y0 < y1) ? y0 : y1;
        }
    }
    if (y0 > top)    top = y0;
    if (y1 > top)    top = y1;
    if (y0 < bottom) bottom = y0;
    if (y1 < bottom) bottom = y1;

    if (path_open && ((path_colour != colour) || (path_length > PATH_MAX_LENGTH))) {
        svg_close_path();
    }
    if (!path_open) {
        char s[32];                 /* in one piece: the file may be completed behind each svg_text */
        sprintf(s, "<path stroke=\"%s\" d=\"", colours[colour]);
        svg_text(s);
        path_open = true;
        path_colour = colour;
        path_length = 0;
        last_x = x0 + 1;            /* anything else than x0 */
    }
    if ((x0 != last_x) || (y0 != last_y)) {
        svg_point('M', x0, y0);
    }
    svg_point('L', x1, y1);
    last_x = x1;
    last_y = y1;
}

static int print_tenths(char *s, int v)
{
    const char *sign = (v < 0) ? "-" : "";
    v = abs(v);
    return (v % 10) ? sprintf(s, "%s%d.%d", sign, v / 10, v % 10) : sprintf(s, "%s%d", sign, v / 10);
}

void Plotter1520 :: svg_point(char c, int px, int py)
{
    char s[32];
    int n = 0;
    s[n++] = c;
    n += print_tenths(s + n, px);
    s[n++] = ' ';
    n += print_tenths(s + n, -py);
    s[n] = 0;
    svg_text(s);
}

void Plotter1520 :: svg_close_path(void)
{
    if (path_open) {
        svg_text(path_end);
        path_open = false;
    }
}

void Plotter1520 :: svg_text(const char *s)
{
    int length = strlen(s);
    if (buffered + length > PLOTTER_BUFFER_SIZE - PLOTTER_TAIL_SIZE) {
        write_buffer();
    }
    memcpy(buffer + buffered, s, length);
    buffered += length;
    path_length += length;
}

int Plotter1520 :: put_tail(char *s, bool in_path)
{
    return sprintf(s, "%s%s", in_path ? path_end : "", svg_end);
}

void Plotter1520 :: write_buffer(void)
{
    if (buffered && !write_error) {
        char tail[PLOTTER_TAIL_SIZE + 1];
        int length = put_tail(tail, path_open);
        memcpy(buffer + buffered, tail, length);
        length += buffered;
        if (file_do_write(file_pos, buffer, length)) {
            file_pos += buffered;
            path_open_saved = path_open;
        } else {
            /* A part of it may be in the file. Complete it as it was, and blank what is behind that:
             * only the blanks can fail, where nothing was written either. */
            write_error = true;
            memset(buffer, ' ', length);
            put_tail(tail, path_open_saved);
            memcpy(buffer, tail, strlen(tail));
            file_do_write(file_pos, buffer, length);
        }
    }
    buffered = 0;
}

void Plotter1520 :: finish(void)
{
    if (!file_open) {
        return;
    }
    svg_close_path();
    write_buffer();
    write_header();
    file_do_close();
    file_open = false;
}

void Plotter1520 :: write_header(void)
{
    /* 5 mm above and below the drawing; the paper is 114 mm wide */
    int y0 = -(top + 9) / 10 - 25;
    int height = (top - bottom + 9) / 10 + 50;
    int n = sprintf(buffer, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"114mm\" height=\"%d.%dmm\" "
            "viewBox=\"-45 %d 570 %d\" style=\"background:#fff\">\n"
            "<g fill=\"none\" stroke-width=\"1.5\" stroke-linecap=\"round\" stroke-linejoin=\"round\"",
            height / 5, (height % 5) * 2, y0, height);
    memset(buffer + n, ' ', PLOTTER_HEADER_SIZE - n);
    buffer[PLOTTER_HEADER_SIZE - 2] = '>';
    buffer[PLOTTER_HEADER_SIZE - 1] = '\n';
    file_do_write(0, buffer, PLOTTER_HEADER_SIZE);
}

void Plotter1520 :: eject(void)
{
    finish();
    page_started = false;
    write_error = false;
    paper_y = 0;
    travel = slack = 0;             /* the same drawing gives the same file */
    wobble = 1;
}
