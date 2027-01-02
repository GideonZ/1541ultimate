#ifndef PCLINK_REPLY_H
#define PCLINK_REPLY_H

#include <stdint.h>

// How much of a reply of the PC may go to the C64 now.
//
// IDEDOS 0.91 looks at the status of the USB FIFO once and then reads two bytes of a sector. With
// one byte there, the second read finds nothing and the rest of the sector is shifted. A sector
// starts at an even place in its reply, so the C64 gets an even number of bytes, however long the
// next one takes. Only the last byte of a reply may be a single one, and the command tells where
// that is. These are the commands of ideservd without a checksum, and the length of the reply:
//
//   N       open      7
//   I       status    a count, that many bytes, and one more
//   G       read      2, and 514 for each sector
//   P S     write     2, and 2 more after the data
//   D       close     2
//   O W C   (old)     1; W: 1 more after the data
//   R       (old)     0, the inverted count (2), that many bytes, and one more
//
// The length of any other reply is not known. There a single byte goes when nothing has followed
// it for a while.
class PCLinkReply
{
    uint8_t command;
    bool data_follows;  // the next bytes of the C64 are the data of a write
    bool in_data;       // they were, so this is the second reply to the command
    uint32_t passed;    // bytes of this reply that went to the C64
    uint8_t start[3];   // the first bytes of this reply

    // The length of this reply when it can be odd and is known by now, else 0
    uint32_t odd_length(uint32_t seen) const
    {
        switch (command) {
        case 'N':
            return 7;
        case 'I':
            return (seen >= 1) ? (uint32_t)start[0] + 2 : 0;
        case 'O': case 'W': case 'C':
            return 1;
        case 'R':
            return (seen >= 3) ? (uint32_t)((start[1] | (start[2] << 8)) ^ 0xFFFF) + 4 : 0;
        }
        return 0;
    }

    bool known(void) const
    {
        switch (command) {
        case 'N': case 'I': case 'G': case 'P': case 'S': case 'D':
        case 'O': case 'W': case 'C': case 'R':
            return true;
        }
        return false;
    }

public:
    PCLinkReply() { reset(); }

    void reset(void)
    {
        command = 0;
        data_follows = false;
        in_data = false;
        passed = 0;
    }

    // Bytes that came from the C64. paused: nothing came for so long that the PC has given up on
    // a command that was not complete.
    void from_c64(const uint8_t *data, int len, bool paused)
    {
        if ((len <= 0) || (command && !passed && !paused)) {
            return; // nothing, or more of the same
        }
        in_data = data_follows && !paused;
        if (!in_data) {
            command = data[0];
        }
        data_follows = false;
        passed = 0;
    }

    // Of the len bytes that have come from the PC, how many go to the C64, which has room for
    // room bytes. They count as passed on. waited: nothing has followed them for a while.
    int to_c64(const uint8_t *data, int len, int room, bool waited)
    {
        int count = (len < room) ? len : room;
        if (count <= 0) {
            return 0;
        }
        for (uint32_t i = passed; (i < sizeof(start)) && (i - passed < (uint32_t)len); i++) {
            start[i] = data[i - passed];
        }
        uint32_t length = odd_length(passed + len);
        bool open_end = !known() || (length && (passed >= length)); // more than there should be
        bool last = open_end ? (waited && (count == len)) : (length && (passed + count == length));
        if (!last) {
            count -= (passed + count) & 1;
        }
        if (!passed && count && !in_data) {
            data_follows = (((command == 'P') || (command == 'S')) && (start[0] == 0x80)) ||
                           ((command == 'W') && (start[0] == 0));
        }
        passed += count;
        return count;
    }
};

#endif
