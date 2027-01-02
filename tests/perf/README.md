# Performance benchmarks

Benchmarks that measure timing or throughput on a real device. The number they
produce is the result rather than a pass or a fail, so they are registered in
`run-tests` under the `perf` category and never run as part of an ordinary run.

| File | Scope |
| --- | --- |
| `temp_auto_cleanup_perf_test.py` | Managed `/Temp` upload latency and throughput, with the device's Temp Auto Cleanup and Temp Subfolders settings enabled, then disabled |
| `typing_speed_perf_test.py` | The two ways the tree types into a menu field, compared on speed and on whether the characters survive |
| `telnet_key_latency_perf_test.py` | What one Telnet keystroke costs, reported separately for a printable character, an arrow key and a lone ESC |
| `rest_latency_perf_test.py` | What a single REST call costs, one route at a time. The runner spends real time on the health sweep and the UI-state gate before every suite, and both are made of REST calls |
| `rest_path_latency_perf_test.py` | The same REST routes on each address of a device (Ethernet and WiFi), every sample kept. `--compare BASE NEW` reports the change of each median with a 95% bootstrap interval, so two firmware builds can be compared |
| `wifi_stream_acceptance_perf_test.py` | Ten minutes each of Wi-Fi audio, and of video with audio in each sound setting, beside a file transfer and a REST probe, against its own figures: at most 3 audio packets in 10 minutes missing outside radio stalls, 99.5% of the VIC frame rate with no frame ended early, transfer rate within 8% and REST median within 10 ms of the rates without streams, and 5 fps for random pixels. Writes a JSON summary |

`pacing.SPLIT_KEY_DRAIN_SECONDS` is not established here. Two instruments
outside this directory already cover it, each with a better oracle than a
benchmark could have: `tests/e2e/io/c64/key_injection_test.py` measures the
rate keys arrive at by reading the machine's own memory, and
`tests/soak/filemanager/menu_navigation_soak_test.py` measures how soon the
result may be read back by driving a real field and reading it while it is
still open. `tests/e2e/doc/key-injection-rate.md` carries the numbers.

## Running

`./run-tests --perf <target>` runs this category; `-s <name>` picks one
benchmark. To invoke a benchmark directly, use an explicit host.

```sh
# Inspect the complete CLI without contacting a device.
tests/perf/temp_auto_cleanup_perf_test.py --help

# Full benchmark: both stages, default warmup and measured counts.
tests/perf/temp_auto_cleanup_perf_test.py -H u64 -p PASSWORD

# One stage only, without touching device config.
tests/perf/temp_auto_cleanup_perf_test.py -H u64 -p PASSWORD \
  --stage enabled --no-config-change
```

`--help` is authoritative for stage selection, warmup and measured counts,
duration, and the disabled-stage upload cap.

Give `rest_latency_perf_test.py` an address rather than a name. An Ultimate 64
answers on both its wired and its wireless address and an Ultimate II+L has
only wireless, so a figure measured on one path says nothing about the other
until both are measured, and the address is what makes it explicit which one
was used.

```sh
tests/perf/rest_latency_perf_test.py -H 192.168.1.15   # u64, wired
tests/perf/rest_latency_perf_test.py -H 192.168.1.71   # u64, wireless
```

## Safety

Run against a dedicated test device. Each stage purges the managed Temp upload
area before it starts and writes many small uploads during measurement. Temp
Auto Cleanup and Temp Subfolders are changed for the duration and restored on
exit, unless `--no-config-change` is used, which then requires a single
`--stage`.

## Rules for extending

- Put a benchmark here only when a duration, throughput or latency number is
  the result. A deterministic functional check belongs in `tests/e2e/`, even if
  it is slow.
- Name executable entry points `*_perf_test.py`. Python only.
- Report through `tests/lib/report.py`; see [its rules](../lib/README.md).
- Keep runs bounded by a duration or count budget, never an open-ended loop.
- Restore any device configuration the benchmark changes and remove generated
  files in a `finally` path or exit handler.
- Document destructive behaviour, configuration changes and expected run time
  here; keep flag-by-flag detail in `--help`.
