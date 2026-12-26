# Stream formats

The packets of the video and audio streams of the Ultimate 64, the Elite II and the C64 Ultimate. The REST API
starts and stops them, with `start` and `stop` over Ethernet and with `start_wifi` and `stop_wifi` over WiFi.
`GET /v1/streams` lists the running streams with their formats.

Video and audio have one destination over Ethernet and one over WiFi, both at the same time. The debug stream runs over
Ethernet only and shares its place with video. A start replaces the destination of that stream on that interface, and a
stop ends the stream whoever started it. An application therefore reads the list before it starts a stream, uses an
interface that is free, and does not replace another destination unless the user agrees. Before it stops a stream, it
checks that the list still names its own address and port.

Each UDP packet holds one stream packet. Numbers of more than one byte have the low byte first.

Video packets, and audio packets over Ethernet, start with a packet number that counts up by one and wraps after 65535.
A gap means that packets were lost. They are not sent again. A network can deliver a packet twice, and a receiver
ignores the copy. A coded picture over WiFi needs all of its packets, in order. Sound packets over WiFi carry a block
number instead, which the two packets of a divided block share. A WiFi stream starts at packet number 0 or block number
0. A change between PAL and NTSC restarts the video stream over WiFi, so its packet number starts at 0 again; the sound
stream goes on with its block numbers. The frame number does not start again: it counts the frames of the C64 and goes
on when a stream is stopped and started.

| Stream | Default port | Over Ethernet | Over WiFi |
| --- | --- | --- | --- |
| Video | 11000 | not encoded | every pixel exact, coded with a context coder |
| Audio | 11001 | 48 kHz, stereo, 16 bit | 16 bit packed without loss, mono or stereo (`channel_mode`), at 48 or 24 kHz (`sample_rate`) |

## Video

The header has the same size over Ethernet and WiFi.

| Bytes | Field | Over Ethernet | Over WiFi |
| --- | --- | --- | --- |
| 0-1 | Packet number | | |
| 2-3 | Frame number, from any start value. A step of more than one means that frames were left out. | | |
| 4-5 | Bit 15: last packet of the picture. Bits 0-14: | number of the first line in this packet, from 0 | number of this packet within the picture, from 0 |
| 6-7 | Pixels per line | 384 | 384 |
| 8 | | lines in this packet: 4 | half the number of lines of the picture, rounded down: 136 for 272, 120 for 240. Valid in the last packet only. |
| 9 | Bits per pixel | 4 | 4 |
| 10-11 | Encoding | 0 | 2 |
| from 12 | | the lines from top to bottom | code |

A picture has 272 lines in PAL and 240 in NTSC. A pixel is a VIC colour number from 0 to 15.

Over Ethernet a line has 192 bytes. Each byte holds two pixels, the left one in the low nibble. A packet holds whole
lines and can be used without any other packet. When a packet is lost, a receiver can keep the old content of its lines.
When the last packet of a picture is lost, the next frame number shows that the picture has ended.

### Video over WiFi

A picture is coded as one piece and cut into packets of 1,440 bytes of code. Only the last one may be shorter. The code
of packet `n` of a picture starts at byte 1,440 * `n` of the code, so a picture is complete when the packets 0 to the
last one have arrived. A picture of random pixels takes about 54,000 bytes.

Byte 8 of the last packet gives the number of lines of the picture: 2 * byte 8. The device may fail to store all lines
of a picture in time. In PAL, byte 8 is then below 136, and in NTSC below 120. It can be 0, and such a picture repeats
the frame number of the one before. A receiver keeps the old content of the lines that are missing.

A packet does not say whether the C64 runs in PAL or NTSC. A picture of 240 lines is either a complete NTSC picture or a
PAL picture that ended early. A receiver that has seen a picture of more than 240 lines since the last start of the
stream can take it as PAL.

The code always describes 272 lines. Lines that the picture does not have are colour 0. In NTSC, a receiver shows the
first 240.

When a packet is missing, the lines decoded from the bytes before the gap are right: a line is right when the decoder
took no byte from after the gap up to the end of that line. The rest of that picture is lost. A receiver can show those
lines or keep the previous picture. The next picture is not affected, because nothing is carried from one picture to
the next.

### The picture code

Pixels are decoded from left to right, lines from top to bottom. Each pixel is four bits, the highest first.

**Neighbours.** `W`, `N`, `NW` and `NE` are the colours to the left, above, above left and above right of the pixel.
A neighbour outside the picture is 0.

**Tables.** There are two tables of 4,096 entries. An entry holds a number `p` from 1 to 511: the share, of 512, that the
next bit is 1. In every picture all entries start at 256. An entry that holds 256 counts as unused, also when it got
back to 256 later.

**Addresses.** `rot(c, k)` rotates 12 bits to the left: `((c << k) | (c >> (12 - k))) & 4095`. With
`a = W | N << 4 | NW << 8` and `b = W | N << 4 | NE << 8`, the addresses of a bit are

    first table:   a ^ rot(a, 1) ^ rot(a, 9)  ^ node
    second table:  b ^ rot(b, 3) ^ rot(b, 11) ^ node

`node` is 1 followed by the bits of this pixel that are already decoded: 1 for the highest bit, up to 15 for the lowest.

**Start value.** When an entry that is read holds 256, a start value takes its place, for coding and for moving. For bit
number `s` (3 for the highest, 0 for the lowest), the colour `N` *agrees* when its bits above bit `s` equal the bits
decoded so far: `(16 | N) >> (s + 1) == node`. The same applies to `W`.

| Condition, the first one that holds | Start value |
| --- | --- |
| `N` and `W` agree, and their bit `s` differs | 300 when the bit of `N` is 1, otherwise 212 |
| `N` agrees | 480 when the bit of `N` is 1, otherwise 32 |
| `W` agrees | 480 when the bit of `W` is 1, otherwise 32 |
| none | 256 |

**Coding and moving.** The bit is coded with `(p + q) >> 1`, where `p` and `q` are the values of the two entries. Then
each entry moves towards the bit, by one eighth of the distance and at least 1, and stays within 1 to 511:

    after a 1:  p = min(511, p + max(1, (511 - p) >> 3))
    after a 0:  p = max(1, p - max(1, p >> 3))

### The arithmetic coder

The coder is binary, with a range of 24 bits, and reads and writes whole bytes. In both directions a 1 takes the lower
part of the range.

**Decoder.** At the start of a picture, `range` is `0xFFFFFF` and `value` is the first three bytes of the code, the first
byte highest. One bit with the share `percent` is decoded like this:

    bound = (range >> 9) * percent
    if value < bound:
        bit = 1; range = bound
    else:
        bit = 0; value = value - bound; range = range - bound
    while range < 0x10000:
        value = value << 8 | next byte of the code
        range = range << 8

A byte past the end of the code of a complete picture is 0. `value` stays below `range`, so both fit in 24 bits.

**Encoder.** A receiver does not need it. It explains the bytes. The encoder keeps the lower end of the range in `low`
and holds back bytes that a carry can still change: one byte `cache`, followed by `pending` bytes of value 255.

    start:  low = 0, range = 0xFFFFFF, no cache, pending = 0

    encode one bit:
        bound = (range >> 9) * percent
        if bit == 1:  range = bound
        else:         low = low + bound; range = range - bound
        while range < 0x10000:
            shift(); range = range << 8

    shift():
        if low < 0xFF0000 or low >= 0x1000000:
            carry = low >> 24
            write (cache + carry) & 255, if there is a cache
            write (255 + carry) & 255, pending times; pending = 0
            cache = (low >> 16) & 255
        else:
            pending = pending + 1
        low = (low & 0xFFFF) << 8

    end of a picture:  shift() four times

The four last calls of `shift()` write what is left of `low`.

### Decoder of a picture

This Python function returns the colour numbers of a whole code, one byte per pixel.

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

## Palette

With `palette=1`, the device also sends the colours of the VIC to the port of the video stream: after every change, and
once a second.

A palette packet has exactly 60 bytes, and its bytes 4-5 hold the value 239. A video packet of 60 bytes with 239 in
these bytes cannot occur: over Ethernet a video packet has 780 bytes, and over WiFi a packet that is not the last one of
its picture has 1,452 bytes. A coded video packet of 60 bytes has bit 15 set and encoding 2, a palette packet encoding 1.

| Bytes | Field |
| --- | --- |
| 0-1 | Number of the palette. It changes with the colours and is not a packet number, so leave it out when counting lost packets. |
| 2-3 | 0 |
| 4-5 | 239 |
| 6-11 | 384, 1, 4 and 1, in fields of the same size as in a video packet. The colours are not encoded. |
| 12-59 | 16 colours in the order of the VIC colour numbers, with one byte each for red, green and blue |

## Audio over Ethernet

A packet has 770 bytes, 4 ms of sound. No WiFi sound packet has this length, so the length of a sound packet tells its
format: 770 bytes are samples, and every other length is coded sound.

| Bytes | Field |
| --- | --- |
| 0-1 | Packet number |
| 2-769 | 192 pairs of samples, left before right. A sample has 16 bits with sign. |

**Know which stream a packet belongs to.** Coded sound that is played as samples is noise at full level and can damage
hearing. Packets of the other interface, or of the stream before, can still arrive after a change. A receiver does this:

- It uses another port for every start, because both interfaces can have the same address, and uses none of them again
  for some time.
- After a start, it reads the entry of its own stream in the list. It drops every packet that does not come from
  `source_ip`, and stops when it does not know the `encoding`: `raw` for video and `pcm` for sound over Ethernet,
  `context` and `rice` over WiFi. Until then it plays silence.
- It receives into a buffer of more than 1,440 bytes, because a longer packet that is cut to 770 bytes looks like samples.
- It drops an Ethernet packet that has not 770 bytes, and a WiFi packet that has 770 bytes or that the decoder below
  refuses.
- When a stream starts, it discards the sound of the one before.

## Audio over WiFi

A block is 8 ms of sound: 384 pairs of samples at 48 kHz, or 192 at 24 kHz. A block is one packet. A block that is too
long for one packet is two packets. Every packet can be decoded alone. No packet is longer than 1,440 bytes.

| Bytes | Field |
| --- | --- |
| 0-1 | Block number, up by one for every block, wrapping after 65535. Both packets of a divided block have the same number. |
| 2 | Bits 4-7: sound format, 0 for the format described here. Bit 0: straight line prediction for channel 0. Bit 1: the same for channel 1. Bit 2: mono, only channel 0 is sent. Bit 3: 24 kHz, otherwise 48 kHz. With bit 2 set, bit 1 is 0. |
| 3 | Half the number of the first pair of the block in this packet: 0, or in the second packet of a divided block the place where it goes on |
| from 4 | Bits, the lowest bit of each byte first. Unused bits of the last byte are 0. |

**Never 770 bytes.** A packet that would have 770 bytes, the length of an Ethernet sound packet, gets one more byte of 0
and has 771 bytes.

**Unknown format.** A receiver must check bits 4-7 of byte 2 first. When they are not 0, it drops the packet, plays
silence for that block and reports an unknown sound format. Of such a packet, only bytes 0-1 and bits 4-7 of byte 2 have
a known meaning. The values 1 to 15 are reserved for other formats.

**Mono and stereo.** A receiver keeps the audio output open in stereo all the time and reads bit 2 of every packet. When
it is set, it plays channel 0 on both sides. It never opens or configures the output again because this bit changed,
which can happen with every block. No fade is needed.

| | Channel 0 | Channel 1 |
| --- | --- | --- |
| Stereo | left | right minus left |
| Mono | (left + right) / 2, rounded down | not sent |

So in stereo, right is channel 0 plus channel 1.

At 48 kHz, stereo samples are equal to those of the Ethernet stream. At 24 kHz, the device filters and halves the rate
before it packs the samples. With `channel_mode=auto`, a block is mono while left and right are practically the same.

### The sound code

A packet holds pair after pair, and for each pair the value of channel 0 and then, in stereo, that of channel 1. Each
channel keeps its own value before `v1`, difference before `d1` and `mean`. At the start of every packet, `v1` and `d1`
are 0 and `mean` is 1,024.

One value is read as follows.

1. `k` is the number of bits of `mean >> 4`: 0 for 0, 1 for 1, 2 for 2 and 3, and so on.
2. Count bits of 1 up to the first 0, at most 8. This is `q`.
3. When `q` is below 8, a 0 has ended the count. Read `k` more bits, the lowest first, as `r`. Then `u = (q << k) | r`.
4. When `q` is 8, no 0 follows. Read 20 bits, the lowest first: they are `u`.
5. The error is `e = u / 2` for an even `u` and `e = -(u + 1) / 2` for an odd one.
6. The difference is `d = e`. With straight line prediction for this channel, it is `d = e + d1`, except for the first
   two values of the channel in a packet, where `d = e`.
7. The value is `v = v1 + d`. Then `v1 = v`, `d1 = d` and `mean = mean + u - (mean >> 3)`.

**Where a packet ends.** A block of 8 ms can take more bytes than fit in one packet. So a packet ends after the last
pair of the block, and also after an even number of pairs when it has at least 1,424 complete bytes, header included,
that is when at least 11,392 bits are used. The block then goes on in a second packet, which starts like every packet.
A receiver applies the same rule, so the packet has no field for the number of pairs. Byte 3 of the second
packet is half the number of pairs of the first. A block is never divided in mono or at 24 kHz.

### Decoder of a sound packet

This Python function returns the number of the first pair, the pairs as `(left, right)` and whether the packet is mono.
It raises `ValueError` for a packet that must not be played.

```python
def decode_sound(packet):
    if not 4 < len(packet) <= 1440:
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

### Lost sound

A receiver compares the block number of a packet with the newest one it has seen: `d = (number - newest) mod 65536`.

| `d` | The packet is |
| --- | --- |
| 0 | the second packet of a divided block, or a repeated packet |
| 1 to 250 | of the next block, or of a later one after a gap of up to 249 blocks, almost 2 seconds |
| 65520 to 65535 | late, at most 16 blocks behind. Drop it. |
| anything else | of a stream that has started again, or that was away for longer. Fill nothing, and go on from this block. |

For a gap, the block number and byte 3, with the end of the packet before, say exactly which pairs are missing. A
receiver never shortens the gap, so sound and picture stay together. It should fill the gap like this:

1. Take the last 20 ms before the gap, left plus right. Find the distance from 2 to 80 ms at which the sound before it
   is most similar, that is with the largest normalised correlation.
2. Repeat the sound of that distance, for left and right alike, and fade it to silence over 40 ms. Limit each side to
   its peak in the last 20 ms before the gap.
3. Blend over 2 ms into the sound after the gap.

A simple receiver may play silence instead, with a fade of about 1 ms on both sides so that it does not click.

The sample rates follow the clock of the C64 and differ slightly from the nominal values. A receiver that plays for a
long time has to adapt to the rate at which the packets arrive.

## Examples

### A picture

The one video packet of a picture that is black with a block of 8 x 8 pixels of colour 1, its left upper corner at
pixel 16 of line 8. It is packet 0 of a PAL stream, of frame 1234, the last packet of the picture,
136 for 272 lines.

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

The decoder gives 384 x 272 colour numbers: 1 for the pixels 16 to 23 of the lines 8 to 15, 0 everywhere else.

### Sound

The one packet of block 0 at 48 kHz, mono. Byte 2 is 4: format 0, mono, no prediction.

```hex
00 00 04 00 21 01 24 00 09 40 02 90 00 09 90 80
04 12 48 50 a0 40 81 02 05 16 16 16 16 16 16 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
00 00 00 00 00 00 00 00 00 00 00 00
```

It decodes to 384 pairs with equal sides. Pairs 0 and 1 are 100, pairs 2 and 3 are 95, and so on down in steps of 5 every
two pairs, to 5 in pairs 38 and 39. All pairs from 40 on are 0.
