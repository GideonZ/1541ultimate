/*
 * telnet_password.h
 *
 * The line editor of the Telnet password prompt: one decoded byte at a time,
 * as SocketStream::get_char() returns them.
 *
 * The bytes reach it after TelnetFilter, so they are all data: the client's
 * Telnet commands are gone, and a 255 is a literal 255 (IAC IAC). The prompt
 * must not look for IAC itself again: it used to discard the two bytes after a
 * 255, which on RISC-V (unsigned char) ate real input after an escaped IAC.
 */
#ifndef TELNET_PASSWORD_H_
#define TELNET_PASSWORD_H_

#include <stdint.h>

class TelnetPasswordLine
{
public:
    enum { MAX_LENGTH = 32 };
    enum Result {
        IGNORED,    // nothing to show (CR, a backspace on an empty line, a full line)
        STORED,     // a character was added: echo '*'
        ERASED,     // the last character was removed: echo "\b \b"
        END,        // end of the line: text() holds the password
    };

    TelnetPasswordLine() { reset(); }

    void reset(void)
    {
        pos = 0;
        buf[0] = 0;
    }

    // One decoded byte (0-255) from the client.
    Result feed(uint8_t ch)
    {
        if (ch == '\r') {
            return IGNORED;     // CR: wait for the LF or NUL that follows it
        }
        if (ch == '\0' || ch == '\n') {
            buf[pos] = 0;
            return END;
        }
        if (ch == '\b' || ch == 0x7F || ch == 0x7E) {   // backspace in some form
            if (pos == 0) {
                return IGNORED;
            }
            --pos;
            return ERASED;
        }
        if (pos >= MAX_LENGTH) {
            return IGNORED;
        }
        buf[pos++] = (char)ch;
        return STORED;
    }

    const char *text(void) const { return buf; }
    int length(void) const { return pos; }

private:
    char buf[MAX_LENGTH + 1];
    int pos;
};

#endif /* TELNET_PASSWORD_H_ */
