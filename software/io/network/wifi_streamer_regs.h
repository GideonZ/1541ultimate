#ifndef WIFI_STREAMER_REGS_H
#define WIFI_STREAMER_REGS_H

// Registers of the Wi-Fi stream block of the gateware (Ultimate 64 family).
// Present when the FPGA reports CAPAB_WIFI_STREAM. All registers are 8 bits wide;
// multi-byte values are written low byte first.

#define WIFI_STREAMER_BASE          (U2P_IO_BASE + 0xC0000)

#define WSTR_VIDEO_TEMPLATE         0x00  // 42 bytes: Ethernet, IP and UDP header of the video stream
#define WSTR_AUDIO_TEMPLATE         0x40  // 42 bytes: same for the audio stream
#define WSTR_TEMPLATE_SIZE          42

#define WSTR_CONTROL                0x80
#define  WSTR_CTRL_VIDEO_ON         0x01
#define  WSTR_CTRL_AUDIO_ON         0x04
#define  WSTR_CTRL_MONO             0x08  // neither mono nor stereo: chosen for every block
#define  WSTR_CTRL_STEREO           0x10  // both set: mono
#define  WSTR_CTRL_HALF_RATE        0x20  // 24 kHz
// Mode, rate and tolerance apply from the next start of audio.

#define WSTR_INTERVAL               0x81  // take at most one frame in N; 1 after reset
#define WSTR_SHOT                   0x82  // write 1 to grab a screenshot; reads 1 until done
#define WSTR_STATUS                 0x83  // a write clears WSTR_STAT_SHORT
#define  WSTR_STAT_VIDEO_BUSY       0x01  // the stream buffer is in use
#define  WSTR_STAT_SHORT            0x02  // a grab ended early
#define  WSTR_STAT_NTSC             0x04
#define  WSTR_STAT_AUDIO_BUSY       0x08  // audio on, or audio packets still queued
#define WSTR_STREAM_BUFFER          0x84  // 4 bytes: address of the ring of the video stream
#define WSTR_SHOT_BUFFER            0x88  // 4 bytes: address of the screenshot buffer
#define WSTR_SHOT_LINES             0x8C  // 2 bytes: lines of the last screenshot
#define WSTR_FRAMES_SENT            0x8E  // 8 bits, wraps
#define WSTR_AUDIO_DROPPED          0x8F  // 8 bits, wraps
#define WSTR_AUDIO_TOLERANCE        0x91  // largest difference of left and right that auto sends as mono
#define  WSTR_TOLERANCE_DEFAULT     16

#define WSTR_RING_SIZE              0x40000  // 256 KB
#define WSTR_RING_ALIGN             0x10000

#define WSTR_LINE_BYTES             192   // 384 pixels, two per byte, left pixel in the low nibble
#define WSTR_LINES_PAL              272
#define WSTR_LINES_NTSC             240
#define WSTR_BUFFER_SIZE            (WSTR_LINE_BYTES * WSTR_LINES_PAL)

#endif
