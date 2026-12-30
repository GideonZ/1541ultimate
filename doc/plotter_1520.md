# Commodore 1520 plotter

The virtual printer can also be a Commodore 1520, the small plotter that draws with four pens. The
drawing is written to an SVG file, which opens in any web browser and stays sharp at any size.

It needs a program that was written for the 1520. Programs for matrix printers don't work with it,
as the 1520 can't print bitmaps.

## Setting it up

The plotter is one of the devices that the virtual printer emulates, so it uses the same settings page,
**Printer Settings**, and the same menu.

| Setting | For the plotter |
|---|---|
| **IEC printer** | Enabled |
| **Bus ID** | 6. That is the number of a 1520, and most programs expect it. The setting takes 4 to 7. |
| **Output file** | The start of the file name, `/Usb0/printer` for example. The drawings are then `/Usb0/printer-001.svg`, `-002.svg` and so on. |
| **Emulation** | `Commodore 1520 plotter` |
| **Output type (Plotter)** | `SVG ideal` or `SVG realistic` |

The other settings are for the matrix printers. They are greyed out while the plotter is
selected, and keep their values. **Output type**, without the addition, is one of them. Printer and plotter can't be used at the same time.

**SVG ideal** draws clean, exact lines. **SVG realistic** draws the way the
mechanism does: slanted lines have steps of 0.2 mm, straight ones are a little shaky, and the pen can
reach the paper late after a long move, so that a corner stays open. How strong these flaws are is an
estimate from the drawings in the 1520 manual. The files are larger.

| `SVG ideal` | `SVG realistic` |
|---|---|
| ![Three curves, exact](plotter_1520/curve.svg) | ![Three curves with the flaws of the mechanism](plotter_1520/curve_realistic.svg) |

### Over the network

The settings can be changed with the REST API, like all others:

```
curl -X PUT "http://<address>/v1/configs/Printer%20Settings/Emulation?value=Commodore%201520%20plotter"
curl -X PUT "http://<address>/v1/configs/Printer%20Settings/Bus%20ID?value=6"
curl -X PUT "http://<address>/v1/configs/Printer%20Settings/IEC%20printer?value=Enabled"
```

## Files and pages

- A file is complete one second after the last data. You can open it then.
- A program that draws later goes on in the same file, below or over what is there, as on a roll of
  paper.
- To start a new file, open the menu (F5), and choose **Printer**, **Flush/Eject**. A change of the
  emulation, the plotter's output type or the output file does the same, and so does deleting the
  finished file.
- When the disk is full, the file keeps what was drawn until then. After making room, use
  **Flush/Eject** to go on in a new file.
- Existing files are never overwritten. A new file gets the number after the highest one in use, as
  the pages of the other printers do. After 999, the numbers that are still free are used.
- **Reset** in the same menu resets the plotter. Data that it has not drawn yet is lost.

The plotter does not imitate the speed of a real one. Nearly all of the time is the program and the
serial bus.

## A first drawing

```basic
10 open 7,6,7:print#7:close 7
20 open 4,6:open 1,6,1
30 print#4,"my first drawing"
40 print#1,"m,0,-150"
50 print#1,"d,200,-150"
60 print#1,"d,100,-10"
70 print#1,"d,0,-150"
80 close 1:close 4
```

![A line of text and a triangle](plotter_1520/first.svg)

The first line resets the plotter. Without it, the pen, the letter size and the position are still
those of the last program.

## Programming

The secondary address, the third number of `OPEN`, selects what is sent:

| Address | Meaning | Values | After a reset |
|---|---|---|---|
| 0 | Text | | |
| 1 | Drawing commands | see below | |
| 2 | Pen | 0 black, 1 blue, 2 green, 3 red | 0 |
| 3 | Letter size | 0 to 3: 80, 40, 20 or 10 letters in a line | 1 |
| 4 | Turned letters | 0 upright, 1 turned to the right | 0 |
| 5 | Dashed lines | 0 solid, 1 to 15: length of a dash in steps | 0 |
| 6 | Upper and lower case | 0 upper case and graphics, 1 lower and upper case | 0 |
| 7 | Reset | none | |

`OPEN 4,6` without a third number is for text.

### Drawing commands

The paper is 480 steps wide, from 0 to 479, and a step is 0.2 mm. Up is positive and down is negative,
to 998 steps either way.

| Command | Meaning |
|---|---|
| `M,x,y` | Move to x,y with the pen up |
| `D,x,y` | Draw a line to x,y |
| `I` | Make the position of the pen the origin for `R`, `J` and `H` |
| `R,x,y` | Move to x,y from that origin, with the pen up |
| `J,x,y` | Draw a line to x,y from that origin |
| `H` | Move to that origin, with the pen up |

- Each `PRINT#` takes one command. What follows it is ignored.
- Only the first three digits of a number count, and what is behind the decimal point is dropped. A
  number with an exponent is 0, so use `INT` for calculated values.
- Lines stop at the edge of the paper.
- Contrary to the user manual of the 1520 (page 24), `H` returns to the origin set by `I`, not to the
  absolute origin. This was verified in both ROM revisions, 325340-01 and 325340-03. Use `M,0,0` to
  return to the absolute origin.

```basic
10 open 7,6,7:print#7:close 7
20 open 1,6,1:open 2,6,2
30 print#1,"m,0,-120":print#1,"i"
40 print#1,"j,470,0"
50 for c=1 to 3:print#2,c
60 print#1,"r,0,0"
70 for x=0 to 470 step 10
80 y=int(100*sin(x/75*c)/c)
90 print#1,"j";x;y
100 next x:next c
110 close 2:close 1
```

![Three curves in three colours](plotter_1520/curve.svg)

### Text

A line of text ends at the left edge, one line lower. That place is then the new point 0,0 for the
drawing commands as well. A line that is too long goes on in the next one.

How far the paper moves depends on the letter size. For larger letters, set the size and send an empty
line first, as line 50 does here. Turned letters are still written from left to right. For text that
runs down the page, send one letter in each line, as line 110 does.

```basic
10 open 7,6,7:print#7:close 7
20 open 4,6:open 2,6,2:open 3,6,3
30 open 5,6,4:open 6,6,6
40 for s=0 to 3
50 print#2,s:print#3,s:print#4
60 print#4,"size";s
70 next
80 print#3,1:print#2,0
90 print#6,1:print#4,"Upper and Lower Case":print#6,0
100 print#5,1:a$="turned"
110 for i=1 to len(a$):print#4,mid$(a$,i,1):next
120 print#5,0
130 close 6:close 5:close 3:close 2:close 4
```

![The four letter sizes, lower case and turned letters](plotter_1520/text.svg)

### Dashed lines

```basic
10 open 7,6,7:print#7:close 7
20 open 1,6,1:open 5,6,5
30 for d=0 to 15 step 3
40 print#5,d
50 print#1,"m,0,";-10-d*6
60 print#1,"d,400,";-10-d*6
70 next
80 print#5,0
90 close 5:close 1
```

![Six lines with longer and longer dashes](plotter_1520/dash.svg)

## Differences from a real 1520

- After a reset, the real plotter draws a small square with each pen. This one doesn't.
- The ROM of the 1520 sometimes takes part of the pen's position for another command after `I`. That
  fault is not copied.

## Which models have it

All models with the virtual printer. The first Ultimate-II doesn't have it in its RISC-V firmware.
