#!/usr/bin/env python3
"""Measures the jitter of the ring oscillators of the TRNG.

Usage: analyze_raw.py log.txt [output prefix]

The log is the UART output of trng_test, with the dump after the first pass. With an output prefix, it also
writes the samples as one byte per bit, for 'ea_non_iid <file> 1' of the NIST SP 800-90B tool.

A ring oscillator that is sampled by a clock gives a regular pattern, that can look random
even when it is fully predictable. Therefore this does not look at the statistics of the bits,
but follows the phase of the ring, and looks at the spectrum of its frequency variations:

* Peaks in this spectrum are regular disturbances, such as a switching regulator. These are
  shown, but do not count as entropy.
* Real jitter makes the phase do a random walk, which gives a flat spectrum. Slow noise comes on
  top of that at the low end, and the resolution of the measurement at the high end. So the lowest
  level is used. It gives s, the standard deviation of the random step per sample.
* The disturbances can swing the frequency so much that this level is too high. Therefore the same
  measurement is done on simulated rings with only these disturbances and a known jitter. The
  jitter that gives the same level is the result.
* A ring of which the frequency gets too close to a multiple of half the clock can not be followed,
  and is not counted.
* Suppose that an attacker knows the exact phase at each sample. The next sample is then only
  uncertain when it is close to one of the two edges. The best guess is wrong with a probability
  of 2 * s * sqrt(2/pi), from which follows the min-entropy per sample.

The result is an upper limit: noise from the supply that has no peaks is counted as well.
"""
import re
import sys
import numpy as np

WINDOW = 4096     # samples per random word, see trng.vhd
WORD_BITS = 16
SAMPLES = 30      # per word of the CSR
VALID = 1 << 31
LOST = 1 << 30

USED = 250000     # samples per ring that are analyzed
BLOCK = 96        # samples per spectrum, to find the frequency
HOP = 8
POINTS = 512
FILTER = 24       # length of the low pass filter, in samples
DECIMATE = 4
SEGMENT = 2048    # for the power spectrum
JITTER = (0.0, 0.0005, 0.001, 0.002, 0.003, 0.005, 0.0075, 0.01, 0.02, 0.04) # of the simulated rings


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


def low_pass(y, length):
    count = len(y)
    window = np.hanning(length + 2)[1:-1]
    size = 1 << int(np.ceil(np.log2(count + length)))
    y = np.fft.ifft(np.fft.fft(y, size) * np.fft.fft(window / window.sum(), size))
    return y[(length - 1) // 2:][:count]


def follow(x):
    """Returns the frequency at each sample: the best continuous path through the spectra"""
    n = len(x)
    blocks = np.lib.stride_tricks.sliding_window_view(x, BLOCK)[::HOP]
    spectra = np.log(np.abs(np.fft.rfft(blocks * np.hanning(BLOCK), POINTS)) + 1e-3)
    first = POINTS // 100
    spectra = spectra[:, first:POINTS // 2 - first]
    count, width = spectra.shape
    reach = 4
    cost = 0.15 * np.abs(np.arange(-reach, reach + 1))
    back = np.zeros((count, width), dtype=np.int8)
    padded = np.full(width + 2 * reach, -1e9)
    score = spectra[0]
    for i in range(1, count):
        padded[reach:-reach] = score
        options = np.lib.stride_tricks.sliding_window_view(padded, 2 * reach + 1) - cost
        best = options.argmax(axis=1)
        back[i] = best - reach
        score = options[np.arange(width), best] + spectra[i]
    path = np.zeros(count, dtype=int)
    path[-1] = score.argmax()
    for i in range(count - 1, 0, -1):
        path[i - 1] = path[i] + back[i, path[i]]
    freq = np.interp(np.arange(n), np.arange(count) * HOP + BLOCK / 2, (path + first) / POINTS)
    return low_pass(freq, 65).real


def measure(x):
    """Returns (frequency at each sample, offsets, power spectrum of the phase steps, level)"""
    x = x - x.mean()
    freq = follow(x)
    for length in (41, 25, FILTER):
        # Shift the ring to frequency zero, and look at the phase that is left
        reference = np.cumsum(freq)
        y = low_pass(x * np.exp(-2j * np.pi * reference), length)
        phase = reference + np.unwrap(np.angle(y)) / (2 * np.pi)
        freq = low_pass(np.gradient(phase), 41).real

    # Power spectrum, scaled such that a random walk gives s^2 at all frequencies
    step = np.diff(phase[200:-200:DECIMATE])
    hann = np.hanning(SEGMENT)
    parts = [step[i:i + SEGMENT] for i in range(0, len(step) - SEGMENT, SEGMENT // 2)]
    power = np.mean([np.abs(np.fft.rfft((p - p.mean()) * hann)) ** 2 for p in parts], axis=0)
    power /= np.sum(hann ** 2) * DECIMATE
    offset = np.fft.rfftfreq(SEGMENT) / DECIMATE
    window = np.hanning(FILTER + 2)[1:-1]
    response = np.abs(np.fft.rfft(window / window.sum(), SEGMENT * DECIMATE))[:len(offset)] ** 2
    use = response > 0.2
    power, offset = power[use] / response[use], offset[use]
    level = np.array([np.median(power[max(1, i - 20):i + 20]) for i in range(len(power))])
    return freq, offset, power, level


def only_disturbances(freq):
    """Removes everything from the frequency variations that does not belong to a peak"""
    spectrum = np.fft.rfft(freq - freq.mean())
    group = len(freq) // (SEGMENT * DECIMATE)
    count = len(spectrum) // group
    power = (np.abs(spectrum[:count * group]) ** 2).reshape(count, group).mean(axis=1)
    level = np.array([np.median(power[max(0, i - 20):i + 20]) for i in range(count)])
    keep = np.convolve(power > 10 * level, np.ones(3), 'same') > 0
    keep = np.repeat(keep, group)
    spectrum[:len(keep)][~keep] = 0
    spectrum[len(keep):] = 0
    return freq.mean() + np.fft.irfft(spectrum, len(freq))


def jitter(bits):
    """Returns (lowest frequency, highest frequency, s, [frequency of a disturbance]); in cycles per
    sample. s is None when it can not be measured."""
    bits = bits[:USED]
    freq, offset, power, level = measure(bits * 2.0 - 1.0)
    low, high = np.percentile(freq, (0.5, 99.5))
    if len(bits) < USED or low < 0.03 or high > 0.47:
        return low, high, None, []
    peaks = sorted(((power[i] / level[i], offset[i]) for i in range(3, len(power) - 1)
                    if power[i] > 50 * level[i] and power[i] == power[i - 1:i + 2].max()), reverse=True)

    found = level[20:-20].min()
    clean = only_disturbances(freq)
    rng = np.random.default_rng(1)
    previous = 0.0
    s = 0.0
    for i, known in enumerate(JITTER):
        phase = np.cumsum(clean + rng.normal(0, known, len(clean)))
        simulated = measure(np.where(phase % 1 < bits.mean(), 1.0, -1.0))[3][20:-20].min()
        if simulated >= found:
            if i:
                part = (found - previous) / (simulated - previous)
                s = np.sqrt(JITTER[i - 1] ** 2 + part * (known ** 2 - JITTER[i - 1] ** 2))
            break
        previous = simulated
    else:
        return low, high, None, []
    return low, high, s, [p for _, p in peaks[:3]]


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sources = read_log(sys.argv[1])
    if not sources:
        sys.exit("No raw samples in this log. They are dumped after the first pass of trng_test.")

    with open(sys.argv[1], errors='replace') as f:
        clock = re.search(r'CPU clock of (\d+) MHz', f.read())
    clock = int(clock.group(1)) * 1000 if clock else None # kHz

    total = 0.0
    print('Source    samples  gaps  frequency       random jitter       min-entropy  regular disturbances')
    print('                         per clock       per clock           per word')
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
        low, high, s, peaks = jitter(bits)
        line += '  %.3f to %.3f' % (low, high)
        if s is None:
            print(line + '  can not be measured; not counted')
            continue
        wrong = min(2 * s * np.sqrt(2 / np.pi), 0.5)
        entropy = -np.log2(1 - wrong) * WINDOW
        total += entropy
        peaks = ', '.join('%.0f kHz' % (p * clock) if clock else '%.5f' % p for p in peaks)
        print(line + '  %.4f%% of period  %6.1f bits  %s' % (100 * s, entropy, peaks))

    print('\nEntropy that goes into each word of %d bits: at most %.0f bits, %.1f times the size of the word'
          % (WORD_BITS, total, total / WORD_BITS))
    if total >= 8 * WORD_BITS:
        print('GOOD: this is still enough when 3/4 of it is noise from the supply.')
    elif total >= 2 * WORD_BITS:
        print('MARGINAL: this depends on how much of it is noise from the supply.')
    else:
        print('TOO LOW: a longer window is needed (g_window_bits).')
    print('This assumes that the rings do not influence each other.')


if __name__ == '__main__':
    main()
