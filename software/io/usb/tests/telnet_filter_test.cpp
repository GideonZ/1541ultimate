// What TelnetFilter lets through to the menu: a client's keys, never its
// Telnet commands. The case it exists for is PuTTY's opening negotiation, whose
// option codes 0x01 (ECHO) and 0x03 (SGA) reached the file browser as Ctrl+A
// and Ctrl+C on RISC-V, where a plain char is unsigned.

#include <vector>

#include "host_test/host_test.h"
#include "telnet_filter.h"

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
