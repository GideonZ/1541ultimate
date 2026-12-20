# Stream formats

The packets of the video and audio streams of the Ultimate 64, the Elite II and the C64 Ultimate. The REST API
starts and stops them, with `start` and `stop` over Ethernet and with `start_wifi` and `stop_wifi` over WiFi.
`GET /v1/streams` lists the running streams with their formats.

Each UDP packet holds one stream packet. Numbers of more than one byte have the low byte first. The packet number counts
up by one and wraps after 65535. A gap means that packets were lost. They are not sent again. A WiFi stream starts at
packet number 0, also when a change between PAL and NTSC restarts it.

| Stream | Default port | Over Ethernet | Over WiFi |
| --- | --- | --- | --- |
| Video | 11000 | not encoded | PackBits, or not encoded with `encoding=raw` |
| Audio | 11001 | 48 kHz, stereo, 16 bit | 24 or 48 kHz (`sample_rate`), mono, 16 bit, or mu-law with `encoding=mulaw` |

## Video

The same header is used over Ethernet and WiFi.

| Bytes | Field |
| --- | --- |
| 0-1 | Packet number |
| 2-3 | Frame number. A step of more than one means that frames were skipped. |
| 4-5 | Bits 0-14: number of the first line in this packet, from 0. Bit 15: last packet of the frame. |
| 6-7 | Pixels per line: 384 |
| 8 | Lines in this packet: 4 when not encoded, 1 to 255 with PackBits. 0 in a last packet that only ends the frame. |
| 9 | Bits per pixel: 4 |
| 10-11 | Encoding: 0 for none, 1 for PackBits |
| from 12 | The lines from top to bottom |

A frame has 272 lines in PAL and 240 in NTSC. A line has 192 bytes before encoding. Each byte holds two pixels, the left
one in the low nibble. A pixel is a VIC colour number from 0 to 15.

A packet holds whole lines and can be decoded without any other packet. When a packet is lost, a receiver can keep the
old content of its lines. When the last packet of a frame is lost, the next frame number shows that the frame has ended.

A WiFi frame can end early, when the device could not store all of its lines in time. The last packet then comes before
line 271 in PAL or 239 in NTSC, with the last lines that were stored or with 0 lines. A receiver keeps the old content
of the lines that are missing.

### PackBits

The lines of a packet are encoded together. The data is a sequence of a count byte `n` and what belongs to it:

| `n` | Meaning |
| --- | --- |
| 0 to 127 | Copy the next `n + 1` bytes. |
| 128 | Not used |
| 129 to 255 | Repeat the next byte `257 - n` times. |

The decoded data of a packet has 192 bytes for each of its lines. Example: `FE 66 01 12 34` gives `66 66 66 12 34`.

## Palette

With `palette=1`, the device also sends the colours of the VIC to the port of the video stream: after every change, and
once a second.

A palette packet has exactly 60 bytes, and its bytes 4-5 hold the value 239. A video packet of 60 bytes that starts at
line 239 is the last one of its frame, so bit 15 is set there.

| Bytes | Field |
| --- | --- |
| 0-1 | Number of the palette. It changes with the colours and is not a packet number, so leave it out when counting lost packets. |
| 2-3 | 0 |
| 4-5 | 239 |
| 6-11 | 384, 1, 4 and 1, in fields of the same size as in a video packet. The colours are not encoded. |
| 12-59 | 16 colours in the order of the VIC colour numbers, with one byte each for red, green and blue |

## Audio over Ethernet

A packet has 770 bytes, 4 ms of sound.

| Bytes | Field |
| --- | --- |
| 0-1 | Packet number |
| 2-769 | 192 pairs of samples, left before right. A sample has 16 bits with sign. |

## Audio over WiFi

A packet has 388 bytes, or 196 with mu-law. It holds 8 ms of sound at 24 kHz and 4 ms at 48 kHz.

| Bytes | Field |
| --- | --- |
| 0-1 | Packet number |
| 2 | Format. Bit 0: 1 for mu-law, 0 for 16 bit. Bit 2: 1 for 24 kHz, 0 for 48 kHz. The other bits are 0. |
| 3 | 0 |
| from 4 | 192 samples, mono. 16 bits with sign, or one byte of G.711 mu-law. |

The sample rates follow the clock of the C64 and differ slightly from the nominal values. A receiver that plays for a
long time has to adapt to the rate at which the packets arrive.
