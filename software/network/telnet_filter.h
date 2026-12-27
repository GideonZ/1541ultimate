/*
 * telnet_filter.h
 *
 * Strips Telnet commands (RFC 854) from the bytes a client sends, so only the
 * keys reach the menu. Byte by byte, so it can sit behind a one-byte recv().
 *
 * The bytes are unsigned: a plain char is unsigned on RISC-V, and the old
 * `buffer[0] == -1` test for IAC never matched there, so a client's opening
 * negotiation (PuTTY: IAC DO ECHO, IAC WILL SGA, ...) reached the file browser
 * as keys. The option codes 0x01 and 0x03 are Ctrl+A and Ctrl+C: select all,
 * copy, "9 files placed on clipboard".
 */
#ifndef TELNET_FILTER_H_
#define TELNET_FILTER_H_

#include <stdint.h>

class TelnetFilter
{
    enum { DATA, COMMAND, OPTION, SUBNEG, SUBNEG_IAC } state;
public:
    enum {
        IAC  = 0xFF,
        SB   = 0xFA,    // subnegotiation: IAC SB ... IAC SE
        SE   = 0xF0,
        WILL = 0xFB,    // WILL, WONT, DO, DONT (0xFB-0xFE) are followed by an option byte
    };

    TelnetFilter() : state(DATA) { }

    // One received byte: the data byte (0-255), or -1 when it belongs to a command.
    int feed(uint8_t b)
    {
        switch (state) {
        case DATA:
            if (b == IAC) {
                state = COMMAND;
                return -1;
            }
            return b;
        case COMMAND:
            if (b == IAC) {         // IAC IAC: the data byte 255
                state = DATA;
                return IAC;
            }
            if (b >= WILL) {
                state = OPTION;
            } else if (b == SB) {
                state = SUBNEG;
            } else {                // NOP, GA, AYT, ...: two bytes in all
                state = DATA;
            }
            return -1;
        case OPTION:
            state = DATA;
            return -1;
        case SUBNEG:
            if (b == IAC) {
                state = SUBNEG_IAC;
            }
            return -1;
        case SUBNEG_IAC:            // IAC SE ends it; IAC IAC is a 255 inside it
            state = (b == SE) ? DATA : SUBNEG;
            return -1;
        }
        return -1;
    }
};

#endif /* TELNET_FILTER_H_ */
