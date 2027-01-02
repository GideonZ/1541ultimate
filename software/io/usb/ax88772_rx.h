#ifndef AX88772_RX_H
#define AX88772_RX_H

#include <stdint.h>
#include <string.h>

// Takes the frames out of what the AX88772 sends over USB.
//
// The adapter collects received frames in bursts of up to 2 KB. Each frame has a header of four
// bytes, its length and the complement of that, and begins at an even place. When frames come in
// quickly, one USB transfer holds more than one, and a frame can go on in the next transfer.
//
// A transfer with exactly one frame, which is what comes most of the time, is passed on in its
// own buffer. Other frames are put together in a second one.
//
// Owner has:
//   uint8_t *ax_get_buffer(void)                a free buffer of AX_RX_BUFFER bytes, or NULL
//   bool ax_frame(uint8_t *buffer, int length)  a frame, behind its header in this buffer; true:
//                                               the buffer is not ours any more
#define AX_RX_BUFFER    1536
#define AX_RX_HEADER    4
#define AX_RX_MIN_FRAME 14

template <class Owner>
class Ax88772Rx
{
    Owner *owner;
    uint8_t *frame;    // where a frame is put together, or NULL; stays here when it is dropped
    uint8_t header[AX_RX_HEADER];
    int have;          // bytes of the header and the frame so far
    int length;        // of the frame, once the header is complete
    bool pad;          // the byte that fills up an odd frame comes next

    static int frame_length(const uint8_t *h)
    {
        int len = (h[0] | (h[1] << 8)) & 0x7FF;
        int inv = ((h[2] | (h[3] << 8)) ^ 0xFFFF) & 0x7FF;
        return ((len == inv) && (len >= AX_RX_MIN_FRAME) && (len <= AX_RX_BUFFER - AX_RX_HEADER)) ? len : -1;
    }

public:
    uint32_t errors;   // transfers with something that is no frame

    Ax88772Rx(Owner *o) : owner(o), frame(NULL), errors(0) { reset(); }

    // What comes next begins with a header
    void reset(void)
    {
        have = 0;
        length = 0;
        pad = false;
    }

    // One USB transfer. Returns true when its buffer is not ours any more.
    bool transfer(uint8_t *data, int size)
    {
        if (!have && !pad && (size >= AX_RX_HEADER)) {
            int len = frame_length(data);
            if ((len > 0) && (size >= len + AX_RX_HEADER) && (size <= ((len + 1) & ~1) + AX_RX_HEADER)) {
                return owner->ax_frame(data, len);
            }
        }
        while (size > 0) {
            if (pad) {
                pad = false;
                data++;
                size--;
                continue;
            }
            if (have < AX_RX_HEADER) {
                header[have++] = *data++;
                size--;
                if (have < AX_RX_HEADER) {
                    continue;
                }
                length = frame_length(header);
                if (length < 0) {
                    // Out of step: a later transfer begins with a header again
                    errors++;
                    reset();
                    return false;
                }
                if (!frame) {
                    frame = owner->ax_get_buffer(); // without one, the frame is skipped
                }
                if (frame) {
                    memcpy(frame, header, AX_RX_HEADER);
                }
                continue;
            }
            int n = length + AX_RX_HEADER - have;
            if (n > size) {
                n = size;
            }
            if (frame) {
                memcpy(frame + have, data, n);
            }
            data += n;
            size -= n;
            have += n;
            if (have == length + AX_RX_HEADER) {
                pad = (length & 1) != 0;
                have = 0;
                if (frame && owner->ax_frame(frame, length)) {
                    frame = NULL;
                }
            }
        }
        return false;
    }
};

#endif
