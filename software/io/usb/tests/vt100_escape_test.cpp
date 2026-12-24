// What Keyboard_VT100 does with an ESC byte: only the gap after it separates
// the ESC key from an arrow or function sequence. The tests hold the
// millisecond timer still and advance it deliberately, so no real time passes.

// Ahead of the firmware headers: integer.h defines a `max` macro that the
// standard containers cannot be parsed after.
#include <deque>

#include "host_test/host_test.h"
#include "keyboard_vt100.h"

// Stream::format() is emitted from the header even though nothing here formats.
// Satisfy its symbol rather than linking the firmware's small_printf.cc.
int _my_vprintf(void (*)(char, void **), void **, const char *, va_list)
{
	return 0;
}

namespace {

// A stream whose bytes the test supplies. -1 means the stream has nothing to
// give, which is what both a quiet socket and a polled UART return.
class ScriptedStream : public Stream
{
	std::deque<int> bytes;
public:
	void feed(int c) { bytes.push_back(c); }
	void feed(const char *text)
	{
		while (*text) {
			bytes.push_back((unsigned char)*text++);
		}
	}
	int get_char(void)
	{
		if (bytes.empty()) {
			return -1;
		}
		int c = bytes.front();
		bytes.pop_front();
		return c;
	}
	bool empty(void) const { return bytes.empty(); }
};

// Poll until a key comes out or `polls` calls have gone by. Callers know how
// many bytes they fed, so needing more polls than that is a defect.
int read_key(Keyboard_VT100& keyboard, int polls)
{
	for (int i = 0; i < polls; i++) {
		int key = keyboard.getch();
		if (key != -1) {
			return key;
		}
	}
	return -1;
}

} // namespace

// The complaint this exists for: a lone ESC over Telnet did nothing until
// another key was pressed, and that key was then lost.
TEST(Vt100Escape, LoneEscapeArrivesAfterTheGap)
{
	host_test_set_ms_timer(1000);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed('\e');
	EXPECT_EQ(keyboard.getch(), -1);  // the ESC is read, nothing is decided yet

	// Still within the gap, so the ESC may yet turn out to be an arrow key.
	host_test_advance_ms_timer(VT100_ESCAPE_ALONE_MS - 1);
	EXPECT_EQ(keyboard.getch(), -1);

	host_test_advance_ms_timer(1);
	EXPECT_EQ(keyboard.getch(), '\e');

	// Delivered once, not on every poll after it.
	EXPECT_EQ(keyboard.getch(), -1);
}

// The byte that releases the ESC must not be swallowed with it.
TEST(Vt100Escape, ByteAfterEscapeIsKeptAndDeliveredNext)
{
	host_test_set_ms_timer(0);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed("\ex");
	EXPECT_EQ(read_key(keyboard, 2), '\e');
	EXPECT_EQ(read_key(keyboard, 2), 'x');
}

// Delivering the ESC on the first -1 would turn an arrow key into an ESC plus
// two typed characters, and in the monitor ESC leaves.
TEST(Vt100Escape, ArrowKeyIsNotBrokenUpByAGapInsideIt)
{
	host_test_set_ms_timer(0);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed('\e');
	EXPECT_EQ(keyboard.getch(), -1);

	// The rest of the sequence has not arrived. This is the -1 that must not be
	// read as "the ESC was alone": a Telnet IAC byte produces exactly this.
	EXPECT_EQ(keyboard.getch(), -1);
	host_test_advance_ms_timer(VT100_ESCAPE_ALONE_MS - 1);
	EXPECT_EQ(keyboard.getch(), -1);

	stream.feed("[B");
	EXPECT_EQ(read_key(keyboard, 2), KEY_DOWN);
}

// A terminal's Backspace key sends DEL and its Delete key sends ESC [ 3 ~. Raw,
// DEL reaches KEY_DELETE, which UIStringEdit applies ahead of the cursor, and
// there is nothing ahead of it at the end of a field.
TEST(Vt100Escape, TerminalBackspaceAndDeleteReachTheirOwnKeys)
{
	host_test_set_ms_timer(0);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed(0x7F);
	EXPECT_EQ(read_key(keyboard, 2), KEY_BACK);

	stream.feed("\e[3~");
	EXPECT_EQ(read_key(keyboard, 4), KEY_DELETE);
}

TEST(Vt100Escape, KnownSequencesStillDecode)
{
	host_test_set_ms_timer(0);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed("\e[A");
	EXPECT_EQ(read_key(keyboard, 3), KEY_UP);
	stream.feed("\e[C");
	EXPECT_EQ(read_key(keyboard, 3), KEY_RIGHT);
	stream.feed("\e[D");
	EXPECT_EQ(read_key(keyboard, 3), KEY_LEFT);
	stream.feed("\eOP");
	EXPECT_EQ(read_key(keyboard, 3), KEY_F1);
	stream.feed("\e[5~");
	EXPECT_EQ(read_key(keyboard, 4), KEY_PAGEUP);
	stream.feed("\eb");
	EXPECT_EQ(read_key(keyboard, 3), KEY_CTRL_B);
}

// Holding ESC repeats it rather than arming one that never arrives.
TEST(Vt100Escape, SecondEscapeReleasesTheFirstAndIsMeasuredOnItsOwn)
{
	host_test_set_ms_timer(0);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed("\e\e");
	EXPECT_EQ(read_key(keyboard, 2), '\e');

	// The second ESC is now the one being waited on, from when it was read.
	EXPECT_EQ(keyboard.getch(), -1);
	host_test_advance_ms_timer(VT100_ESCAPE_ALONE_MS);
	EXPECT_EQ(keyboard.getch(), '\e');
}

// The millisecond timer is 16 bits and wraps about every 65s; an ESC pressed
// just before a wrap must still be delivered on the gap.
TEST(Vt100Escape, GapIsMeasuredAcrossATimerWrap)
{
	host_test_set_ms_timer((uint16_t)(0 - (VT100_ESCAPE_ALONE_MS / 2)));
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed('\e');
	EXPECT_EQ(keyboard.getch(), -1);

	host_test_advance_ms_timer(VT100_ESCAPE_ALONE_MS);
	EXPECT_EQ(keyboard.getch(), '\e');
}

// A key the user interface pushes in is not displaced by a byte handed back.
TEST(Vt100Escape, PushedKeyOutranksAHandedBackByte)
{
	host_test_set_ms_timer(0);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	keyboard.push_head('q');
	stream.feed("\ex");
	EXPECT_EQ(read_key(keyboard, 2), 'q');
	EXPECT_EQ(read_key(keyboard, 2), '\e');
}

// clear_buffer() drops a half-read sequence, so the ESC that armed the decoder
// must not be delivered afterwards.
TEST(Vt100Escape, ClearBufferDropsAPendingEscape)
{
	host_test_set_ms_timer(0);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed('\e');
	EXPECT_EQ(keyboard.getch(), -1);

	keyboard.clear_buffer();
	host_test_advance_ms_timer(VT100_ESCAPE_ALONE_MS * 2);
	EXPECT_EQ(keyboard.getch(), -1);
}

// A Telnet client sends its Enter key as CR LF (RFC 854), or CR NUL. The LF is
// 0x0A, the same code as KEY_CTRL_J, the file browser's joystick swap: passed
// through, every Enter in the Telnet menu also swapped the joystick ports.
TEST(Vt100Escape, TelnetEnterIsOneReturn)
{
	host_test_set_ms_timer(1000);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed("\r\n");
	EXPECT_EQ(read_key(keyboard, 2), KEY_RETURN);
	EXPECT_EQ(read_key(keyboard, 4), -1);  // the LF is part of the Enter
	EXPECT_TRUE(stream.empty());

	stream.feed('\r');
	stream.feed(0);
	EXPECT_EQ(read_key(keyboard, 2), KEY_RETURN);
	EXPECT_EQ(read_key(keyboard, 4), -1);  // and so is the NUL of CR NUL
}

// The LF may come in a later packet than its CR: quiet polls in between must
// not end the pair.
TEST(Vt100Escape, TelnetEnterSurvivesAGapBeforeTheLineFeed)
{
	host_test_set_ms_timer(1000);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed('\r');
	EXPECT_EQ(read_key(keyboard, 2), KEY_RETURN);
	EXPECT_EQ(read_key(keyboard, 4), -1);
	stream.feed('\n');
	EXPECT_EQ(read_key(keyboard, 4), -1);
}

// The Return can make the user interface push a key of its own before the LF
// has been read: the context menu's "Enter" pushes KEY_RIGHT into the browser.
// That key is not from the client, so the LF still completes the Enter.
TEST(Vt100Escape, PushedKeyDoesNotEndTheTelnetEnter)
{
	host_test_set_ms_timer(1000);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed('\r');
	EXPECT_EQ(read_key(keyboard, 2), KEY_RETURN);
	keyboard.push_head(KEY_RIGHT);
	stream.feed('\n');
	EXPECT_EQ(read_key(keyboard, 2), KEY_RIGHT);
	EXPECT_EQ(read_key(keyboard, 4), -1);  // the LF is still part of the Enter
	EXPECT_TRUE(stream.empty());
}

// A byte handed back after an ESC came from the client, so it counts: ESC then
// Enter is the ESC key, then one Return.
TEST(Vt100Escape, HandedBackReturnStillPairsWithItsLineFeed)
{
	host_test_set_ms_timer(1000);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed("\e\r\n");
	EXPECT_EQ(read_key(keyboard, 2), '\e');
	EXPECT_EQ(read_key(keyboard, 2), KEY_RETURN);
	EXPECT_EQ(read_key(keyboard, 4), -1);
	EXPECT_TRUE(stream.empty());
}

// Ctrl+J on its own is still Ctrl+J, also right after an Enter.
TEST(Vt100Escape, LoneLineFeedIsStillCtrlJ)
{
	host_test_set_ms_timer(1000);
	ScriptedStream stream;
	Keyboard_VT100 keyboard(&stream);

	stream.feed('\n');
	EXPECT_EQ(read_key(keyboard, 2), KEY_CTRL_J);

	stream.feed("\r\n\n");
	EXPECT_EQ(read_key(keyboard, 2), KEY_RETURN);
	EXPECT_EQ(read_key(keyboard, 4), KEY_CTRL_J);  // the second LF is a key
	EXPECT_EQ(read_key(keyboard, 4), -1);
}
