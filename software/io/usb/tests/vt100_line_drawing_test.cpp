// What Screen_VT100 sends for a box line in each "Telnet Line Drawing" mode:
// the DEC Special Graphics set (VT100), Unicode box drawing (UTF-8), + - |
// (ASCII) or the DOS box characters (CP437). The C64 menu's line characters are
// the codes below 32.

#include <string>

#include "host_test/host_test.h"
#include "screen_vt100.h"

int _my_vprintf(void (*)(char, void **), void **, const char *, va_list)
{
	return 0;
}

// screen.cc is not linked; Screen_VT100 never calls it.
void Screen::set_status(const char *, int)
{
}

namespace {

class CapturingStream : public Stream
{
public:
	std::string out;
	int write(const char *buffer, int n) { out.append(buffer, n); return n; }
	void charout(int c) { out.push_back((char)c); }
	int get_char(void) { return -1; }
};

// The bytes one call of output() sends, after the constructor's set-up bytes.
std::string draw(int mode, const char *text)
{
	CapturingStream stream;
	Screen_VT100 screen(&stream);
	screen.set_line_drawing(mode);
	screen.apply_line_drawing();
	stream.out.clear();
	screen.output(text);
	return stream.out;
}

// A box's top edge: corner, line, line, corner, then plain text.
const char box_top[] = { 1, 2, 2, 3, 'h', 'i', 0 };

} // namespace

TEST(Vt100LineDrawing, Vt100UsesTheGraphicsSet)
{
	EXPECT_EQ(draw(LINE_DRAWING_VT100, box_top), std::string("\x1b(0lqqk\x1b(Bhi"));
}

TEST(Vt100LineDrawing, Utf8SendsBoxDrawingCharacters)
{
	EXPECT_EQ(draw(LINE_DRAWING_UTF8, box_top),
	          std::string("\xE2\x94\x8C\xE2\x94\x80\xE2\x94\x80\xE2\x94\x90hi"));
	// a side and T pieces: vertical line, T left, T down (10 and 13 are a newline
	// and a carriage return, not lines)
	const char sides[] = { 4, 12, 8, 0 };
	EXPECT_EQ(draw(LINE_DRAWING_UTF8, sides), std::string("\xE2\x94\x82\xE2\x94\xA4\xE2\x94\xAC"));
}

TEST(Vt100LineDrawing, AsciiSendsPlainCharacters)
{
	EXPECT_EQ(draw(LINE_DRAWING_ASCII, box_top), std::string("+--+hi"));
	const char sides[] = { 4, 5, 6, 0 };
	EXPECT_EQ(draw(LINE_DRAWING_ASCII, sides), std::string("|++"));
}

TEST(Vt100LineDrawing, Cp437SendsOneByteBoxCharacters)
{
	EXPECT_EQ(draw(LINE_DRAWING_CP437, box_top), std::string("\xDA\xC4\xC4\xBFhi"));
	const char sides[] = { 4, 12, 8, 5, 6, 0 };
	EXPECT_EQ(draw(LINE_DRAWING_CP437, sides), std::string("\xB3\xB4\xC2\xC0\xD9"));
	const char diamond[] = { 19, 0 };   // '`' in the mapping; no printable CP437 diamond
	EXPECT_EQ(draw(LINE_DRAWING_CP437, diamond), std::string("*"));
}

TEST(Vt100LineDrawing, LeavingVt100ModeEndsTheGraphicsSet)
{
	CapturingStream stream;
	Screen_VT100 screen(&stream);
	screen.output((char)2);             // into the graphics set
	stream.out.clear();
	screen.set_line_drawing(LINE_DRAWING_UTF8);
	screen.apply_line_drawing();
	screen.output('a');
	EXPECT_EQ(stream.out, std::string("\x1b(Ba"));
}

namespace {

// Another task changes the setting while the screen is writing: the setter is
// called from inside the stream, right after the write number `at`.
class InterruptingStream : public CapturingStream
{
	void wrote(void) { if (screen && (count++ == at)) { screen->set_line_drawing(mode); } }
public:
	Screen_VT100 *screen;
	int at, mode, count;
	InterruptingStream() : screen(NULL), at(0), mode(0), count(0) { }
	int write(const char *buffer, int n) { CapturingStream::write(buffer, n); wrote(); return n; }
	void charout(int c) { CapturingStream::charout(c); wrote(); }
};

} // namespace

// The interleaving from the review of #1240: the change arrives after ESC ( 0 is
// written. The redraw goes on in VT100 mode, and the next one starts by leaving
// the graphics set.
TEST(Vt100LineDrawing, ChangeAfterEnteringTheGraphicsSet)
{
	InterruptingStream stream;
	Screen_VT100 screen(&stream);
	stream.out.clear();
	stream.mode = LINE_DRAWING_UTF8;
	stream.screen = &screen;
	screen.output((char)2);
	screen.output((char)2);
	EXPECT_EQ(stream.out, std::string("\x1b(0qq"));
	screen.apply_line_drawing();
	screen.output((char)2);
	EXPECT_EQ(stream.out, std::string("\x1b(0qq\x1b(B\xE2\x94\x80"));
}

// From each mode to each other mode, at each write of a redraw: the redraw is
// all in the old mode, and the next one all in the new mode.
TEST(Vt100LineDrawing, ChangeDuringOutputWaitsForTheNextRedraw)
{
	const char edge[] = { 1, 2, 'x', 2, 3, 0 }; // ends in the graphics set
	for (int from = LINE_DRAWING_VT100; from <= LINE_DRAWING_CP437; from++) {
		for (int to = LINE_DRAWING_VT100; to <= LINE_DRAWING_CP437; to++) {
			if (from == to) {
				continue;
			}
			for (int at = 0; at < 5; at++) {
				InterruptingStream stream;
				Screen_VT100 screen(&stream);
				screen.set_line_drawing(from);
				screen.apply_line_drawing();
				stream.out.clear();
				stream.at = at;
				stream.mode = to;
				stream.screen = &screen;
				screen.output(edge);
				EXPECT_EQ(stream.out, draw(from, edge));

				stream.out.clear();
				screen.apply_line_drawing();
				screen.output(edge);
				std::string leave = (from == LINE_DRAWING_VT100) ? "\x1b(B" : "";
				EXPECT_EQ(stream.out, leave + draw(to, edge));
			}
		}
	}
}

TEST(Vt100LineDrawing, UnknownModeIsVt100)
{
	EXPECT_EQ(draw(7, box_top), std::string("\x1b(0lqqk\x1b(Bhi"));
}
