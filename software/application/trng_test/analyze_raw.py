#!/usr/bin/env python3
"""Measures the jitter of the ring oscillators of the TRNG.

Usage: analyze_raw.py log.txt [output prefix]

The log is the UART output of trng_test after pressing 'r'. With an output prefix, it also
writes the samples as one byte per bit, for 'ea_non_iid <file> 1' of the NIST SP 800-90B tool.

A ring oscillator that is sampled by a clock gives a regular pattern, that can look random
even when it is fully predictable. Therefore this does not look at the statistics of the bits,
but follows the phase of the ring. The part of the phase that moves at random is the jitter:

* The phase is averaged over blocks of N samples. For a random walk with a standard deviation
  of s per sample, the second difference of these averages has a variance proportional to
  N * s^2. A constant frequency, and a slow drift of it by temperature or voltage, drop out.
* This is done for several N, and the lowest s is used. For small N the resolution of the
  measurement adds to it, and for large N the slow noise does.
* Suppose that an attacker knows the exact phase at each sample. The next sample is then only
  uncertain when it is close to one of the two edges. The best guess is wrong with a probability
  of 2 * s * sqrt(2/pi), from which follows the min-entropy per sample.
"""
import re
import sys
import numpy as np

WINDOW = 4096     # samples per random word, see trng.vhd
WORD_BITS = 16
SAMPLES = 30      # per word of the CSR
VALID = 1 << 31
LOST = 1 << 30


def read_log(name):
    sources, current = {}, None
    with open(name, errors='replace') as f:
        for line in f:
            line = line.strip()
            match = re.match(r'--- RAW (\d) ---', line)
            if match:
                current = sources[int(match.group(1))] = []
            elif line.startswith('---'):
                current = None
            elif current is not None and re.fullmatch(r'([0-9A-Fa-f]{8})+', line):
                current += [int(line[i:i+8], 16) for i in range(0, len(line), 8)]
            elif current is not None and line:
                sys.exit('Damaged line in the log: ' + line[:80])
    return {k: np.array(v, dtype=np.uint32) for k, v in sources.items()}


def segments(words):
    """Splits at the places where samples were lost, and unpacks the bits"""
    if not np.all(words & VALID):
        sys.exit('Damaged data: word without valid flag')
    starts = np.flatnonzero(words & LOST)
    for part in np.split(words, starts[starts > 0]):
        yield ((part[:, None] >> np.arange(SAMPLES, dtype=np.uint32)) & 1).astype(np.uint8).ravel()


def jitter(bits):
    """Returns (frequency, {block size: s}, too large to measure for some block size);
    in cycles of the ring per sample"""
    x = bits * 2.0 - 1.0
    x -= x.mean()
    n = len(x)
    spectrum = np.abs(np.fft.rfft(x * np.hanning(n)))
    k = int(np.argmax(spectrum))
    freq = k / n
    result, too_large = {}, False
    for size in (32, 64, 128, 256, 512, 1024, 2048, 4096):
        blocks = n // size
        # The block has to see several periods of the pattern
        if blocks < 100 or min(freq, 0.5 - freq) * size < 4:
            continue
        y = x[:blocks * size] * np.exp(-2j * np.pi * freq * np.arange(blocks * size))
        weight = np.hanning(size) / np.hanning(size).sum()
        y = (y.reshape(blocks, size) * weight).sum(axis=1)
        step = np.diff(np.angle(y)) / (2 * np.pi)
        second = np.diff(step)
        second -= np.round(second)
        deviation = np.sqrt(np.mean(second ** 2))
        if deviation < 0.2:  # above this, it is not clear which way the phase went
            # Contribution of the step of each single sample to the second difference
            gain = np.cumsum(np.concatenate((weight, -2 * weight, weight)))
            result[size] = deviation / np.sqrt(np.sum(gain ** 2))
        else:
            too_large = True
    return freq, result, too_large


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sources = read_log(sys.argv[1])
    if not sources:
        sys.exit("No raw samples in this log. Press 'r' after a pass of trng_test.")

    total = 0.0
    print('Source    samples  gaps  frequency   jitter per clock   min-entropy per word')
    for source, words in sorted(sources.items()):
        parts = list(segments(words))
        if len(sys.argv) > 2:
            np.concatenate(parts).tofile('%s%d.bin' % (sys.argv[2], source))
        bits = max(parts, key=len)
        label = 'Ring %d' % source if source else 'XOR'
        line = '%-8s %8d  %4d' % (label, len(bits), len(parts) - 1)
        if source == 0:
            print(line + '  (only for the NIST tool)')
            continue
        if bits.min() == bits.max():
            print(line + '  does not run')
            continue
        freq, result, too_large = jitter(bits)
        if not result:
            print(line + '  %.5f     %s; not counted' % (freq, 'too large to measure' if too_large else 'can not be measured'))
            continue
        size = min(result, key=result.get)
        s = result[size]
        entropy = -np.log2(1 - 2 * s * np.sqrt(2 / np.pi)) * WINDOW
        total += entropy
        print(line + '  %.5f     %.4f%% of period   %6.1f bits   (N = %d)' % (freq, 100 * s, entropy, size))

    print('\nEntropy that goes into each word of %d bits: about %.0f bits' % (WORD_BITS, total))
    if total >= 2 * WORD_BITS:
        print('GOOD: at least twice the size of the word.')
    elif total >= WORD_BITS:
        print('MARGINAL: more than the size of the word, but not twice.')
    else:
        print('TOO LOW: less than the size of the word. A longer window is needed (g_window_bits).')
    print('This assumes that the rings do not influence each other, and that the jitter is not\n'
          'caused by something that an attacker can see or control, like the supply voltage.')


if __name__ == '__main__':
    main()
