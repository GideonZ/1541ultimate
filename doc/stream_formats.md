# Stream formats

This document describes the UDP packets of the video and audio streams of the Ultimate 64, the Elite II and the C64
Ultimate.

| Stream | Default port | Over Ethernet | Over WiFi |
| --- | --- | --- | --- |
| Video | 11000 | Uncompressed | Compressed without loss |
| Audio | 11001 | 16 bit, stereo, 48 kHz | 16 bit, compressed without loss, stereo or mono, 48 or 24 kHz |

- [Starting and stopping](#starting-and-stopping)
- [Common rules](#common-rules)
- [Video packets](#video-packets) and [palette packets](#palette-packets)
- [Audio packets](#audio-packets)
- [Decoding WiFi video](#decoding-wifi-video)
- [Decoding WiFi audio](#decoding-wifi-audio)
- [Examples](#examples)

## Starting and stopping

| REST call | Effect |
| --- | --- |
| `GET /v1/streams` | Lists the running streams with their destinations and formats |
| `start`, `stop` | Start and stop a stream over Ethernet |
| `start_wifi`, `stop_wifi` | Start and stop a stream over WiFi |

Video and audio each have one destination per interface. Both interfaces can send at the same time. The debug stream
uses Ethernet only and shares its destination with video.

A start replaces the destination on that interface. A stop ends the stream, whoever started it. An application
therefore:

1. Reads the list before a start and uses a free interface: one without an entry for this stream. For video over
   Ethernet, there must be no debug stream either.
2. Replaces another destination only if the user agrees.
3. Stops a stream only while the list names its own address and port.

## Common rules

- A UDP packet holds one stream packet, of up to 1,452 bytes. Receive it whole.
- Numbers of more than one byte are little endian. Bit 0 is the lowest bit.
- Lost packets are not sent again. A packet can arrive twice; ignore the copy.

| Number | Used by | Meaning |
| --- | --- | --- |
| Packet number | Video, Ethernet audio | Goes up by 1 per packet and wraps after 65535. A gap means lost packets. |
| Block number | WiFi audio | Goes up by 1 per block of 8 ms and wraps after 65535. |
| Frame number | Video | Counts the frames of the C64, from any start value. It continues when a stream is stopped and started. |

A WiFi stream starts with packet number or block number 0. A change between PAL and NTSC sets the packet number of
WiFi video back to 0 without implying loss. The block number of the audio continues.

## Video packets

A picture has 384 x 272 pixels in PAL and 384 x 240 in NTSC. A pixel is a VIC colour number from 0 to 15.

| Bytes | Field | Over Ethernet | Over WiFi |
| --- | --- | --- | --- |
| 0-1 | Packet number | | |
| 2-3 | Frame number. A step of more than 1 means that frames were left out. | | |
| 4-5 | Bit 15 | 1 in the last packet of the picture | the same |
| | Bits 0-14 | First line in this packet, from 0 | Number of this packet in the picture, from 0 |
| 6-7 | Pixels per line | 384 | 384 |
| 8 | Lines | 4, the lines in this packet | In the last packet: half the lines of the picture, rounded down. Not valid in other packets. |
| 9 | Bits per pixel | 4 | 4 |
| 10-11 | Encoding | 0 | 2 |
| from 12 | Data | Pixels | Code |

Drop a packet with another encoding. Encoding 1 is a [palette packet](#palette-packets).

A frame number 32,768 or more ahead of the newest one modulo 65,536 is late. After a long pause, use the next
frame as a fresh reference if the order is ambiguous.

### Ethernet

A packet has 780 bytes and holds 4 complete lines of 192 bytes, from top to bottom. A byte holds two pixels, the left
one in bits 0-3.

Every packet can be used alone. If one is lost, keep the old content of its lines. If the last packet of a picture is
lost, the next frame number marks the end of the picture.

### WiFi

The code of a picture is cut into pieces of 1,440 bytes. Only the last piece can be shorter. Packet `n` holds the code
from byte 1,440 * `n`. A picture is complete when the packets from 0 to the last one have arrived. A picture of random
pixels takes about 54,000 bytes. The code is at most 835,588 bytes, in at most 581 packets (indices 0 to 580).
While assembling a picture, keep the first end marker. Drop a conflicting end marker or a packet past the end.

**Number of lines.** The picture has 2 * byte 8 lines, with byte 8 of the last packet:

| Byte 8 | Picture |
| --- | --- |
| 136 | Complete in PAL |
| 120 | Complete in NTSC, or ended early in PAL |
| Any other value | Ended early, because the device could not store all lines in time. Keep the old content of the missing lines. |

Byte 8 can be 0. This single packet repeats the frame number of the picture before and leaves its lines in place.

No field names PAL or NTSC. After a picture of more than 240 lines, a receiver can assume PAL until the packet
numbers start at 0 again (not counting the wrap after 65535).

**Lost packets.** A line is correct if it was decoded without a byte from after the gap. The rest of the picture is
lost. Show the correct lines, or keep the previous picture. If the last packet is lost, the number of lines is unknown; use
that of the previous picture. The next picture is not affected, because every picture is coded alone.

## Palette packets

With `palette=1`, the device also sends the VIC colours to the port of the video stream, after every change and once a
second.

A packet is a palette packet if it has 60 bytes and bytes 4-5 hold 239. No video packet has both.

| Bytes | Field |
| --- | --- |
| 0-1 | Number of the palette. It changes with the colours. It is not a packet number, so do not use it to count lost packets. |
| 2-3 | 0 |
| 4-5 | 239 |
| 6-7 | 384 |
| 8 | 1 |
| 9 | 4 |
| 10-11 | 1 |
| 12-59 | 16 colours in the order of the VIC colour numbers. Each has one byte for red, green and blue. |

Without palette packets, a receiver uses VIC colours of its own choice.

## Audio packets

The length tells the format:

| Length | Format |
| --- | --- |
| 770 bytes | Ethernet: samples |
| 5 to 1,440 bytes, except 770 | WiFi: code |

Code that is played as samples is loud noise. Packets of the other interface or of an earlier stream can still arrive
after a change. A receiver therefore:

1. Uses another local port for every start, and does not use an old one again for a while, for example a minute.
2. Reads the entry of its stream in the list after the start, and drops all packets until then.
3. Accepts packets only from the `source_ip` of that entry, and only if it knows the `encoding`: `raw` (video) and
   `pcm` (audio) for Ethernet, `context` (video) and `rice` (audio) for WiFi.
4. Drops packets with the wrong length for the interface, and WiFi packets that the decoder rejects.
5. Uses a receive buffer of more than 1,440 bytes. A smaller one can cut a packet to 770 bytes.
6. Discards the audio of the earlier stream when a new one starts.

### Ethernet

| Bytes | Field |
| --- | --- |
| 0-1 | Packet number |
| 2-769 | 192 pairs of samples (4 ms), left before right. A sample is a signed 16-bit number. |

### WiFi

A block is 8 ms of audio: 384 pairs of samples at 48 kHz, or 192 at 24 kHz. It is sent in one packet, or in two if it
is too long. Every packet can be decoded alone and has at most 1,440 bytes.

| Bytes | Field |
| --- | --- |
| 0-1 | Block number. Both packets of a divided block have the same one. |
| 2 | Flags, see below |
| 3 | Half the number of the first pair in this packet. It is 0, except in the second packet of a divided block. |
| from 4 | Code, bit 0 of each byte first. Unused bits of the last byte are 0. |

| Bits of byte 2 | Meaning |
| --- | --- |
| 0 | Channel 0 uses straight line prediction |
| 1 | Channel 1 uses straight line prediction. Always 0 in mono. |
| 2 | 1: mono, 0: stereo |
| 3 | 1: 24 kHz, 0: 48 kHz |
| 4-7 | Format. 0 is the format described here, 1 to 15 are reserved. |

If a packet would have 770 bytes, a byte of 0 is added at its end.

**Unknown format.** After checking the length, check bits 4-7. If they are not 0, play 8 ms of silence and report an
unknown format. Only bytes 0-1 and these bits have a known meaning then.

**Channels.**

| | Channel 0 | Channel 1 | Left | Right |
| --- | --- | --- | --- | --- |
| Stereo | left | right - left | channel 0 | channel 0 + channel 1 |
| Mono | (left + right) / 2, rounded down | not sent | channel 0 | channel 0 |

Mono and stereo can change with every block. Keep the audio output open in stereo; no fade is needed. With
`channel_mode=auto`, a block is mono while left and right are practically the same.

**Quality.** At 48 kHz in stereo, the samples are equal to those of the Ethernet stream. At 24 kHz, the device filters
the audio and halves the rate before it is coded.

### Lost audio

Over WiFi, compare the block number with the newest one received: `d = (number - newest) mod 65536`.

| `d` | Meaning |
| --- | --- |
| 0 | Second packet of a divided block, or a copy |
| 1 to 250 | Next block, or a later one after a gap of up to 249 blocks (2 seconds) |
| 65520 to 65535 | Late by up to 16 blocks. Drop it. |
| Any other value | The stream was started again or was away for longer. Continue from this block and fill nothing. |

The block number, byte 3 and the end of the packet before the gap tell which pairs are missing. Over Ethernet, every
missing packet number stands for 192 pairs; drop late packets there too.

Fill a gap with audio of the same length, so that audio and video stay together:

1. Take the last 20 ms before the gap, left plus right. Find the distance between 2 and 80 ms at which the earlier
   audio is most similar (largest normalised correlation).
2. Repeat the last part of the audio, as long as that distance, for left and right, and fade it to silence over 40 ms.
   Limit left and right each to its peak in the last 20 ms before the gap.
3. Blend into the audio after the gap over 2 ms.

A simple receiver can play silence instead, with a fade of about 1 ms at both ends to avoid clicks.

**Sample rate.** The rate follows the clock of the C64 and differs slightly from 48 or 24 kHz. A receiver that plays
for a long time must adapt to the rate at which packets arrive.

## Decoding WiFi video

The code always describes 272 lines. Lines that the picture does not have are colour 0; in NTSC, show the first 240.

`decode_picture` returns the colour numbers of a complete code, one byte per pixel:

```python
def decode_picture(code):
    def rot(c, k):
        return ((c << k) | (c >> (12 - k))) & 4095

    first, second = [256] * 4096, [256] * 4096
    code = bytes(code)
    value = int.from_bytes((code + bytes(3))[:3], "big")
    at, span = 3, 0xFFFFFF
    picture = bytearray(384 * 272)

    def colour(x, y):
        return picture[y * 384 + x] if 0 <= x < 384 and y >= 0 else 0

    for y in range(272):
        for x in range(384):
            w, n = colour(x - 1, y), colour(x, y - 1)
            a = w | n << 4 | colour(x - 1, y - 1) << 8
            b = w | n << 4 | colour(x + 1, y - 1) << 8
            a ^= rot(a, 1) ^ rot(a, 9)
            b ^= rot(b, 3) ^ rot(b, 11)
            node = 1
            for s in (3, 2, 1, 0):
                start = 256
                n_agrees = (16 | n) >> (s + 1) == node
                w_agrees = (16 | w) >> (s + 1) == node
                n_bit, w_bit = n >> s & 1, w >> s & 1
                if n_agrees and w_agrees and n_bit != w_bit:
                    start = 300 if n_bit else 212
                elif n_agrees:
                    start = 480 if n_bit else 32
                elif w_agrees:
                    start = 480 if w_bit else 32
                p, q = first[a ^ node], second[b ^ node]
                p = start if p == 256 else p
                q = start if q == 256 else q

                bound = (span >> 9) * ((p + q) >> 1)
                if value < bound:
                    bit, span = 1, bound
                    p = min(511, p + max(1, (511 - p) >> 3))
                    q = min(511, q + max(1, (511 - q) >> 3))
                else:
                    bit, value, span = 0, value - bound, span - bound
                    p = max(1, p - max(1, p >> 3))
                    q = max(1, q - max(1, q >> 3))
                while span < 0x10000:
                    value = value << 8 | (code[at] if at < len(code) else 0)
                    at, span = at + 1, span << 8

                first[a ^ node], second[b ^ node] = p, q
                node = node << 1 | bit
            picture[y * 384 + x] = node & 15
    return bytes(picture)
```

**Order.** Pixels are decoded from left to right and lines from top to bottom. A pixel is four bits, the highest
first. All state is reset for every picture.

**Context.** `W`, `N`, `NW` and `NE` are the colours to the left, above, above left and above right. Outside the
picture they are 0. `node` is a 1 followed by the bits of this pixel that are already decoded, so it is 1 for the
first bit.

**Tables.** Two tables of 4,096 entries hold the probability that the next bit is 1, from 1 to 511 in units of 1/512.
All entries start at 256. With `rot` as a rotation to the left within 12 bits, the addresses are:

    a = W | N << 4 | NW << 8     first table:   a ^ rot(a, 1) ^ rot(a, 9)  ^ node
    b = W | N << 4 | NE << 8     second table:  b ^ rot(b, 3) ^ rot(b, 11) ^ node

**Start value.** An entry of 256 counts as unused, even if it returned to 256 later. A start value replaces it, both
for decoding the bit and for the update. A neighbour *agrees* if its higher bits equal the bits decoded so far. The
first row that applies gives the value for bit `s`:

| Condition | Bit `s` of the neighbour is 1 | It is 0 |
| --- | --- | --- |
| `N` and `W` agree, but differ in bit `s` | 300 (bit of `N`) | 212 (bit of `N`) |
| `N` agrees | 480 | 32 |
| `W` agrees | 480 | 32 |
| None agrees | 256 | 256 |

**Update.** The bit is decoded with the mean of the two values, rounded down. Each entry then moves towards the bit by
one eighth of the distance, at least by 1, and stays within 1 to 511.

**Arithmetic decoder.** It works with a range of 24 bits and reads whole bytes. A 1 takes the lower part of the range.
After the end of the code of a complete picture, it reads bytes of 0. The matching encoder is in
`tests/lib/stream_encoder.py`.

## Decoding WiFi audio

`decode_sound` returns the number of the first pair in the block, the pairs as `(left, right)`, and whether the packet
is mono. It raises `ValueError` for a packet that must not be played:

```python
def decode_sound(packet):
    if not 4 < len(packet) <= 1440 or len(packet) == 770:
        raise ValueError("wrong length")
    flags = packet[2]
    if flags >> 4:
        raise ValueError("unknown sound format")
    mono = bool(flags & 4)
    size = 192 if flags & 8 else 384
    first = 2 * packet[3]
    if first and (first >= size or flags & 12) or flags & 6 == 6:
        raise ValueError("invalid header")
    at = 32                                   # position in bits, after the header

    def bit():
        nonlocal at
        if at >= 8 * len(packet):
            raise ValueError("the packet is too short")
        value = packet[at >> 3] >> (at & 7) & 1
        at += 1
        return value

    def bits(count):
        return sum(bit() << i for i in range(count))

    v1, d1, mean = [0, 0], [0, 0], [1024, 1024]
    pairs = []
    for i in range(size - first):
        values = [0, 0]
        for c in range(1 if mono else 2):
            k = (mean[c] >> 4).bit_length()
            q = 0
            while q < 8 and bit():
                q += 1
            u = (q << k) | bits(k) if q < 8 else bits(20)
            e = -(u >> 1) - 1 if u & 1 else u >> 1
            d = e + d1[c] if flags >> c & 1 and i >= 2 else e
            values[c] = v1[c] + d
            v1[c], d1[c] = values[c], d
            mean[c] += u - (mean[c] >> 3)
        left = values[0]
        pairs.append((left, left) if mono else (left, left + values[1]))
        if i % 2 == 1 and at >> 3 >= 1424:
            break
    if first + len(pairs) != size and (first or flags & 12):
        raise ValueError("only stereo at 48 kHz is divided, and into two packets")
    end = (at + 7) >> 3
    if end == 770:                            # the length of Ethernet sound: one more byte of 0
        end = 771 if packet[-1] == 0 else 0
    if end != len(packet) or any(not -32768 <= v <= 32767 for pair in pairs for v in pair):
        raise ValueError("invalid packet")
    return first, pairs, mono
```

**Order.** For each pair, the packet holds the value of channel 0 and then, in stereo, that of channel 1. Each channel
has its own state: the value before `v1`, the difference before `d1` and `mean`. At the start of every packet, `v1`
and `d1` are 0 and `mean` is 1,024.

**A value** is decoded in these steps:

1. `k` is the number of bits needed for `mean >> 4`, and 0 for 0.
2. `q` is the number of 1 bits before the first 0, at most 8. The 0 is read too, but none follows after eight 1 bits.
3. If `q` is below 8, read `k` bits as `r`, the lowest first: `u = (q << k) | r`. If `q` is 8, read 20 bits as `u`,
   the lowest first.
4. The error is `e = u / 2` if `u` is even, and `e = -(u + 1) / 2` if it is odd.
5. The difference is `d = e`. With straight line prediction it is `d = e + d1`, except for the first two values of the
   channel in a packet.
6. The value is `v = v1 + d`. Then `v1 = v`, `d1 = d` and `mean = mean + u - (mean >> 3)`.

**End of a packet.** A packet ends after the last pair of the block. In stereo at 48 kHz, it also ends after an even
number of pairs as soon as it has at least 1,424 complete bytes, header included. The block then continues in a second
packet. No field gives the number of pairs, so a receiver must apply the same rule.

## Examples

### Video

This is the only packet of a PAL picture: packet 0, frame 1234, 272 lines. The picture is black, with a block of 8 x 8
pixels of colour 1.

```hex
00 00 d2 04 00 80 80 01 88 04 02 00 ff ff fe ff
fa df 6c 72 cc 93 ad f4 cf cf 61 ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
ff ff ff ff ff ba 8f 11
```

The decoder gives colour 1 for the pixels 16 to 23 of the lines 8 to 15, and 0 for all others.

### Audio

This is block 0 in mono at 48 kHz, without prediction.

```hex
00 00 04 00 21 01 24 00 09 40 02 90 00 09 90 80
04 12 48 50 a0 40 81 02 05 16 16 16 16 16 16 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00
```

It decodes to 384 pairs in which left and right are equal. Pairs 0 and 1 are 100, pairs 2 and 3 are 95, and so on in
steps of 5 down to 5 in pairs 38 and 39. All later pairs are 0.
