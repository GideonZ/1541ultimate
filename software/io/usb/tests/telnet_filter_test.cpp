// What TelnetFilter lets through to the menu: a client's keys, never its
// Telnet commands. The case it exists for is PuTTY's opening negotiation, whose
// option codes 0x01 (ECHO) and 0x03 (SGA) reached the file browser as Ctrl+A
// and Ctrl+C on RISC-V, where a plain char is unsigned.

#include <string>
#include <vector>

#include "host_test/host_test.h"
#include "telnet_filter.h"
#include "telnet_password.h"

namespace {

// The data bytes the filter passes for `bytes`, in order.
std::vector<int> filter(TelnetFilter& telnet, const std::vector<int>& bytes)
{
	std::vector<int> out;
	for (int b : bytes) {
		int c = telnet.feed((uint8_t)b);
		if (c >= 0) {
			out.push_back(c);
		}
	}
	return out;
}

} // namespace

TEST(TelnetFilter, PuttyOpeningNegotiationIsNoKeys)
{
	TelnetFilter telnet;
	// IAC WILL NAWS, TSPEED, TTYPE, NEW-ENVIRON; IAC DO ECHO; IAC WILL SGA; IAC DO SGA
	std::vector<int> putty = { 0xFF, 0xFB, 0x1F, 0xFF, 0xFB, 0x20, 0xFF, 0xFB, 0x18,
	                           0xFF, 0xFB, 0x27, 0xFF, 0xFD, 0x01, 0xFF, 0xFB, 0x03,
	                           0xFF, 0xFD, 0x03 };
	EXPECT_EQ(filter(telnet, putty).size(), (size_t)0);
	// and the keys after it come through
	EXPECT_EQ(telnet.feed('a'), 'a');
	EXPECT_EQ(telnet.feed('\r'), '\r');
}

TEST(TelnetFilter, LinuxTelnetOpeningNegotiationIsNoKeys)
{
	TelnetFilter telnet;
	// inetutils telnet to port 23, defaults: DO/WILL ENCRYPT, DO SGA, WILL TTYPE,
	// NAWS, TSPEED, LFLOW, LINEMODE, NEW-ENVIRON, DO STATUS, WILL XDISPLOC, and
	// DO ECHO after the server's WILL ECHO
	std::vector<int> linux_telnet = { 0xFF, 0xFD, 0x26, 0xFF, 0xFB, 0x26, 0xFF, 0xFD, 0x03,
	                                  0xFF, 0xFB, 0x18, 0xFF, 0xFB, 0x1F, 0xFF, 0xFB, 0x20,
	                                  0xFF, 0xFB, 0x21, 0xFF, 0xFB, 0x22, 0xFF, 0xFB, 0x27,
	                                  0xFF, 0xFD, 0x05, 0xFF, 0xFB, 0x23, 0xFF, 0xFD, 0x01 };
	EXPECT_EQ(filter(telnet, linux_telnet).size(), (size_t)0);
	// its Enter is CR NUL; both bytes are data here (Keyboard_VT100 pairs them)
	EXPECT_EQ(telnet.feed('\r'), '\r');
	EXPECT_EQ(telnet.feed(0x00), 0x00);
}

TEST(TelnetFilter, KeysPassUnchanged)
{
	TelnetFilter telnet;
	std::vector<int> keys = { 'S', 'D', 0x01, 0x03, 0x0A, 0x1B, '[', 'A', 0x7F };
	std::vector<int> out = filter(telnet, keys);
	EXPECT_EQ(out.size(), keys.size());
	for (size_t i = 0; i < keys.size() && i < out.size(); i++) {
		EXPECT_EQ(out[i], keys[i]);
	}
}

TEST(TelnetFilter, SubnegotiationIsSwallowedWhole)
{
	TelnetFilter telnet;
	// IAC SB TTYPE IS "XTERM" IAC SE, then IAC SB NAWS 0 80 0 24 IAC SE: the
	// payload holds bytes that are keys elsewhere (0x00, 'X', 0x18).
	std::vector<int> sb = { 0xFF, 0xFA, 0x18, 0x00, 'X', 'T', 'E', 'R', 'M', 0xFF, 0xF0,
	                        0xFF, 0xFA, 0x1F, 0x00, 0x50, 0x00, 0x18, 0xFF, 0xF0 };
	EXPECT_EQ(filter(telnet, sb).size(), (size_t)0);
	EXPECT_EQ(telnet.feed('x'), 'x');
}

TEST(TelnetFilter, DoubledIacIsOneDataByte)
{
	TelnetFilter telnet;
	EXPECT_EQ(telnet.feed(0xFF), -1);
	EXPECT_EQ(telnet.feed(0xFF), 0xFF);
	// inside a subnegotiation it stays inside
	std::vector<int> sb = { 0xFF, 0xFA, 0x1F, 0xFF, 0xFF, 0x50, 0xFF, 0xF0 };
	EXPECT_EQ(filter(telnet, sb).size(), (size_t)0);
	EXPECT_EQ(telnet.feed('y'), 'y');
}

TEST(TelnetFilter, TwoByteCommandsTakeNoMore)
{
	TelnetFilter telnet;
	// IAC NOP, IAC AYT: two bytes each, so the 'k' after them is a key
	std::vector<int> cmds = { 0xFF, 0xF1, 0xFF, 0xF6, 'k' };
	std::vector<int> out = filter(telnet, cmds);
	EXPECT_EQ(out.size(), (size_t)1);
	if (!out.empty()) {
		EXPECT_EQ(out[0], 'k');
	}
}

// The password prompt (TelnetPasswordLine) gets the bytes after TelnetFilter, as
// SocketStream::get_char() returns them. It used to look for IAC itself as well
// and discard the two bytes after a 255: with unsigned char (RISC-V) an escaped
// IAC then ate real input. Feeds the bytes through both, as the prompt sees them.
namespace {

std::string password_line(TelnetFilter& telnet, TelnetPasswordLine& line, const std::vector<int>& bytes, bool& ended)
{
	ended = false;
	for (int b : bytes) {
		int c = telnet.feed((uint8_t)b);
		if (c >= 0 && line.feed((uint8_t)c) == TelnetPasswordLine::END) {
			ended = true;
			break;
		}
	}
	return std::string(line.text(), line.length());
}

} // namespace

TEST(TelnetPassword, EscapedIacIsOnePasswordCharacter)
{
	TelnetFilter telnet;
	TelnetPasswordLine line;
	bool ended;
	// IAC IAC 'a' CR LF: the password is 255 'a', and the CR LF ends it
	std::string pw = password_line(telnet, line, { 0xFF, 0xFF, 'a', '\r', '\n' }, ended);
	EXPECT_TRUE(ended);
	EXPECT_EQ(pw.size(), (size_t)2);
	EXPECT_EQ((uint8_t)pw[0], 0xFF);
	EXPECT_EQ(pw[1], 'a');
}

TEST(TelnetPassword, NegotiationInsideThePasswordIsNotTyped)
{
	TelnetFilter telnet;
	TelnetPasswordLine line;
	bool ended;
	// "se" IAC DO ECHO "cret" CR NUL (Linux telnet's Enter): the reply to our
	// IAC WILL ECHO arrives while the user types
	std::string pw = password_line(telnet, line, { 's', 'e', 0xFF, 0xFD, 0x01, 'c', 'r', 'e', 't', '\r', 0x00 }, ended);
	EXPECT_TRUE(ended);
	EXPECT_EQ(pw, std::string("secret"));
}

TEST(TelnetPassword, BackspaceAndLength)
{
	TelnetPasswordLine line;
	EXPECT_EQ(line.feed(0x7F), TelnetPasswordLine::IGNORED);    // nothing to erase
	EXPECT_EQ(line.feed('x'), TelnetPasswordLine::STORED);
	EXPECT_EQ(line.feed('\b'), TelnetPasswordLine::ERASED);
	for (int i = 0; i < TelnetPasswordLine::MAX_LENGTH; i++) {
		EXPECT_EQ(line.feed('p'), TelnetPasswordLine::STORED);
	}
	EXPECT_EQ(line.feed('q'), TelnetPasswordLine::IGNORED);      // the line is full
	EXPECT_EQ(line.feed('\n'), TelnetPasswordLine::END);
	EXPECT_EQ(line.length(), TelnetPasswordLine::MAX_LENGTH);
}
