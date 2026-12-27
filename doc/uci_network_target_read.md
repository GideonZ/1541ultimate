# UCI network target: READ_SOCKET when nothing is queued

This note adds to `uci_network_target.docx`, which lists only the statuses `00` and `01` for READ_SOCKET. It covers what the command answers when the socket has no data, and how a program should poll for data.

The command is `$03 $10 <handle> <length lo> <length hi>`, for a UDP or TCP socket that an OPEN command returned.

## What READ answers when nothing is queued

READ never waits for data. On an open socket with nothing queued it answers at once with

- a reply of two bytes, `$FF $FF`: the length is `$FFFF`, and no data follows;
- the status `02,NO DATA: 11`, where 11 is the error number (EWOULDBLOCK) of the receive that found nothing.

`02` is not an error: the socket is open and later data will arrive. A READ on a handle the target does not own answers the same way with `02,NO DATA: 9`.

Two answers are not "no data":

- Length 0 with status `00,OK` is a zero-length UDP datagram. It is data; the socket stays open.
- `01,CONNECTION CLOSED BY HOST` on a TCP socket means the peer closed the connection. No more data will come.

Data that arrives after a READ answered no data is returned by a later READ, whole and once. On TCP the bytes keep their order across empty READs.

## Firmware that waits

Earlier firmware waited up to about 40 ms inside an empty READ before it answered. A program written for no-wait firmware still works there: the answer is the same, each empty READ just costs 40 ms.

To find out which one a program is running on, time one READ on an open socket with nothing queued, against a CIA timer, and compare with a limit between the two cases:

```
start   = CIA timer
READ on an open, empty socket, up to the reply being ready
elapsed = start - CIA timer          ; the timer counts down
if elapsed > 10000 cycles (about 10 ms): this firmware waits
```

The reply is ready when the interface leaves Command Busy. Without the wait this takes well under one video frame; with it, about 40000 cycles. The socket must really be empty: with data queued, a READ is quick on any firmware. `tests/e2e/io/command_interface/net_read_timing.asm` reads the CIA2 timers this way and times READs from a 6502 program.

On firmware that waits, read less often: one READ per video frame or per main loop pass, not a tight loop of READs.

## Polling

Bound a wait for data by time, never by a number of READs. The same number of empty READs takes almost no time on one firmware and 40 ms each on another, so a count is no deadline.

Use a clock that does not depend on the CPU speed:

- the CIA timers and the CIA time-of-day clock count real time. On an Ultimate 64 Elite at 48 MHz a video frame was still 17095 CIA cycles in NTSC mode (about 1.02 million cycles a second, as at 1 MHz). Only the 6510 runs faster; a loop that counts its own instructions or READs does not keep time;
- video frames (the raster, or the KERNAL jiffy clock) do too.

A poll that gives up after two seconds, in pseudo-code:

```
deadline = now + 2 seconds
loop:
    READ the socket
    if status is 00 and length > 0: use the data; done
    if status is 01:                the peer closed; done
    if now >= deadline:             give up
    (do other work, or wait one frame)
    goto loop
```

In 6502, with the KERNAL interrupt running, so that the jiffy clock low byte at `$A2` counts 60 (NTSC) or 50 (PAL) a second. This waits at most 120 jiffies, which is 2 seconds in NTSC; the signed subtraction works as long as the loop looks at the clock within 128 jiffies of the deadline. `read_socket` is the program's own routine that sends one READ and returns with carry set if it got data:

```
        lda $a2
        clc
        adc #120            ; the deadline, in jiffies
        sta deadline
poll    jsr read_socket     ; carry set: data taken
        bcs got_data
        lda $a2
        sec
        sbc deadline        ; now - deadline, negative before the deadline
        bmi poll
        ; the deadline passed: give up here
```

A program that runs with interrupts off reads a CIA timer instead and subtracts, as `net_read_timing.asm` does.

## Tests

`tests/e2e/io/command_interface/net_target_test.py` covers this in the scenarios `read-empty-answers-at-once`, `read-data-after-empty-reply` and `read-empty-latency` (the last one times single READs from a 6502 program and reports the median, the worst and the share ready within one video frame).
