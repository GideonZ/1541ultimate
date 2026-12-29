/*
 * Commodore 1520 plotter, drawn into an SVG file.
 *
 * Follows the plotter's own ROM (325340-03), as disassembled by Soci/Singular from the dump by
 * Jim Brain and Greg King (Project 64 Reloaded). The shapes of the letters come from VICE's
 * drv-1520.c, written by Olaf Seibert (GPL, version 2 or later).
 *
 * This file is free software: GNU General Public License, version 3 or later.
 */
#ifndef PLOTTER_1520_H
#define PLOTTER_1520_H

#include <stdint.h>

#define PLOTTER_WIDTH       480     /* steps of 0.2 mm */
#define PLOTTER_HEIGHT      999     /* up and down from the origin */
#define PLOTTER_BUFFER_SIZE 1024
#define PLOTTER_HEADER_SIZE 256
#define PLOTTER_TAIL_SIZE   16      /* room in the buffer for what completes the file */

class Plotter1520
{
    /* ---- the plotter ---- */
    int channel;                    /* secondary address, or -1: not listening */
    int stage;                      /* of a command on the channels 1 to 7 */
    uint8_t command;
    int first_number;
    int num_value, num_digits;
    bool num_negative, num_tail;

    int x, y;                       /* where the pen is, from the origin; may be off the paper */
    int origin_x, origin_y;         /* the relative origin */
    int paper_x, paper_y;           /* where the pen really is: it stops at the edge */
    int colour, size, dash;
    bool rotated, lower_case, quoted, pen_down;
    bool realistic;                 /* draw as the mechanism does, not as it should */
    int travel;                     /* steps with the pen up, since the last line */
    int slack;                      /* of the carriage, in tenths of a step */
    uint32_t wobble;

    void number_start(void);
    bool number_feed(uint8_t b);
    void number_done(void);
    void text(uint8_t b);
    void draw_char(const char *strokes);
    void carriage_return(void);
    void move(int to_x, int to_y, bool pen);
    void draw(int x0, int y0, int x1, int y1, int steps);
    void draw_steps(int x0, int y0, int x1, int y1);
    int shake(void);

    /* ---- the SVG file ---- */
    char buffer[PLOTTER_BUFFER_SIZE];
    int buffered;
    uint32_t file_pos;              /* where the buffer goes: behind the last line written */
    bool page_started, file_open, path_open, write_error;
    bool path_open_saved;           /* how the file on the disk ends */
    int path_colour, path_length;
    int last_x, last_y;             /* tenths of a step */
    int top, bottom;                /* what the lines cover, in steps */

    void svg_line(int x0, int y0, int x1, int y1);
    void svg_text(const char *s);
    void svg_point(char c, int px, int py);
    void svg_close_path(void);
    void write_buffer(void);
    void write_header(void);
    static int put_tail(char *s, bool in_path);

protected:
    /* The file of the current page. open(true) starts a new one, open(false) goes on with it. */
    virtual bool file_do_open(bool new_page) = 0;
    virtual bool file_do_write(uint32_t pos, const char *data, int length) = 0;
    virtual void file_do_close(void) = 0;

public:
    Plotter1520();
    virtual ~Plotter1520() { }

    void listen(int secondary);     /* -1: a new bus command, what is not complete is dropped */
    void data(uint8_t b);
    void eoi(void);                 /* the byte before this one was the last one */
    void reset(void);
    void set_realistic(bool on);    /* a change starts a new file */

    bool busy(void) { return file_open; }
    void finish(void);              /* make the file complete and close it; the page can go on */
    void eject(void);               /* and the next line starts a new file */
};

#endif
