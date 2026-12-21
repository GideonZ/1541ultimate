# ADR — HTTPS transport architecture for Ultimate devices

**Status** · Proposed, open for discussion

**Decision** · Pending maintainer agreement for each product

**Related work** · [Target 6 HTTPS](https://github.com/GideonZ/1541ultimate/pull/936) · [Hardware randomness](https://github.com/GideonZ/1541ultimate/pull/953) · [TLS sockets](https://github.com/GideonZ/1541ultimate/pull/1095)

## 1. Context

The goal is for C64 applications to access HTTPS services through the existing target 6 HTTP interface. For example, a program could request data from an HTTPS-only API by supplying its URL and let the firmware authenticate the server.

The open design questions concern network ownership, TLS performance, hardware compatibility and traffic between processors.

## 2. Decision to be made

Which products and network configurations should the first release support? For each of them, where should DNS, TCP and TLS run?

The proposal is to keep one target 6 interface and [evaluate each product separately](https://github.com/GideonZ/1541ultimate/pull/936#issuecomment-7888802821). An Ethernet-only cartridge and a board with a built-in ESP32 can use different implementations while presenting the same commands, response framing and failure behavior to C64 programs.

## 3. Mandatory requirements

- Preserve the existing HTTP interface and plain HTTP behavior.
- Authenticate the server, including its certificate chain, validity period and hostname. Require suitable time and entropy sources.
- Reject insecure fallback from HTTPS to HTTP.
- Bound operation and cleanup times, support cancellation and allow a subsequent request to succeed.
- Prevent reuse of stale sessions after a controller restart.
- Meet the agreed resource limits on each supported device.

Check these requirements per product. Exclude an option that cannot meet a mandatory requirement. Mark unverified requirements as pending and record the missing test. A high score cannot qualify an implementation for release.

## 4. Considered alternatives

| Option | DNS and TCP | TLS | Advantages | Challenges |
|---|---|---|---|---|
| A — ESP32 networking | ESP32 | ESP32 | Existing integration and fast controller cryptography | Wi-Fi only, separate network stack and controller dependency |
| B — Split architecture | Ultimate | ESP32 | Ultimate routing over Ethernet or Wi-Fi, with controller cryptography | Both HTTP bytes and TLS records cross the processor link. Session handling must coordinate both sides. |
| C — Native implementation | Ultimate | Ultimate | Unified network stack and potential support for devices without an ESP32 | Handshake latency, memory pressure and availability of suitable entropy on each device |

The source of randomness can be decided separately from the location of TLS. A common API could support different sources across products. [Gideon's feedback](https://github.com/GideonZ/1541ultimate/pull/936#issuecomment-7877372677) distinguishes occasional requests for random bytes from transferring TLS records between processors.

## 5. Proposed decision matrix per product

### Product scope and results

These are candidates for discussion. No release scope or backend has been approved. Each row has its own scores out of 100. Keep separate rows for board revisions or optional modules when they change which options are feasible.

| Product | A | B | C | First question to resolve |
|---|---:|---:|---:|---|
| C64 Ultimate | — | — | — | How do small requests and sustained downloads compare over Ethernet with Wi-Fi off? |
| Ultimate 64 Elite II | — | — | — | Can we reproduce the results on this board with its own firmware and FPGA build? |
| Ultimate 64 Elite | — | — | — | Can native TLS on the Nios II meet the agreed connection deadline? |
| Ultimate 64 | — | — | — | Which controller, network routes and memory budget are available on the target revision? |
| Ultimate-II without ESP32 | N/A | N/A | — | Does this target have the networking and resources required for inclusion? |
| Ultimate-II+ without ESP32 | N/A | N/A | — | Can the local implementation meet the time, entropy and memory requirements? |
| Ultimate-II+L without ESP32 | N/A | N/A | — | What handshake and memory costs does this CPU incur? |

**N/A** means the option requires unavailable hardware. **—** means unscored. For any product requiring Ethernet, exclude A. For a configuration without an ESP32, only C remains among these alternatives. If it cannot meet the requirements, defer that configuration. Never select an option solely because it is the only one left.

### Scoring sheet

Use one copy per product and configuration. Record the board revision, firmware and FPGA builds, required network routes, representative workload and reviewer. The proposed weights are a starting point. Agree on changes before scoring. The common API is mandatory across products. The former cross-device compatibility weight is proposed for product-specific transfer performance, so short requests and sustained transfers can be assessed separately.

| Criterion | Weight | A | B | C |
|---|---:|:---:|:---:|:---:|
| Handshake performance | 25% | — | — | — |
| Ethernet and Wi-Fi support | 20% | — | — | — |
| Sustained transfer rate | 15% | — | — | — |
| Interprocessor communication overhead | 15% | — | — | — |
| Implementation maturity | 15% | — | — | — |
| Memory requirements | 10% | — | — | — |
| **Weighted total** | **100%** | — | — | — |

Score only optional network coverage beyond the required routes. If a criterion cannot distinguish the eligible options, omit it for every option on that sheet and normalize the remaining weights. For processor traffic, measure link utilization and bytes per payload byte. Use application throughput for the transfer rate.

Agree on thresholds for each criterion. Rate each option from 0 to 5, where 0 means poor fit, 3 means workable and 5 means excellent fit. Higher scores favor lower overhead and lower memory use. Leave unknowns blank. Calculate a total only when every applicable rating has evidence. Compare totals within a single product and configuration. Do not average across devices.

**Score out of 100** = 20 × sum of (weight × rating) / sum of weights.

## 6. Evidence and limits

**Target 6 validation.** A passed host validation and CI. The reported HTTPS identity installation failure prevented end-to-end hardware validation. A separate local integration of B passed host and loopback tests with a simulated controller. The complete target 6 path over physical Ethernet with Wi-Fi disabled remains unverified.

**Hardware measurements.** [JC's comparison](https://github.com/GideonZ/1541ultimate/pull/936#issuecomment-7888802821) reports the following rates in KiB/s. The split design used a 256 KiB LAN download, TLS 1.2 and five runs per configuration. The Nios native figure comes from an earlier benchmark. None of these figures represents a complete target 6 acceptance test.

| Product and route | B as posted | B with experimental fix | C on existing CPU |
|---|---:|---:|---:|
| C64 Ultimate, Ethernet | 90 | 123 | 171 |
| C64 Ultimate, Wi-Fi | 78 | 98 | — |
| Ultimate 64 Elite, Ethernet | 105 | 141 | 34.8 |
| Ultimate 64 Elite, Wi-Fi | 91 | 116 | — |

Avoiding repeated transmission of a block while the controller was busy reduced traffic **toward** the module from 2.45 to 1.12 bytes per payload byte. Verify the fix in the build under test. Peak RAM was not reported.

On the C64 Ultimate, C had higher sustained Ethernet throughput while B established connections faster. JC estimated a crossover near 6 MB for one certificate chain and the experimental fix. That estimate depends on transfer size, connection reuse and [handshake measurements](https://github.com/GideonZ/1541ultimate/pull/953#issuecomment-7705127642) taken with different TLS versions and library settings. The Elite results cannot be assigned to the Elite II.

**Native TLS candidates.** Keep separate results for each build of C.

- [Gideon's simulation](https://github.com/GideonZ/1541ultimate/pull/936#issuecomment-7897608986) predicts 2.6–3.0 seconds for the two P-384 CA chains with revised RISC-V caches, forwarding and default Mbed TLS settings. This configuration still needs hardware validation.
- [Chris's TRX64 report](https://github.com/GideonZ/1541ultimate/pull/936#issuecomment-7897125675) cites a 1.405-second handshake on a C64 Ultimate with dedicated FPGA acceleration. That bitstream has a different resource budget. [Jondalar offered to help benchmark it](https://github.com/GideonZ/1541ultimate/pull/936#issuecomment-7904967369). Confirm resource fit and equivalent test conditions before applying the result to a production board.

### Comparable measurements still needed

For each product, use the same server, certificate chain, TLS version, cipher suite and route where supported. Record any differences. Separate cold handshakes from reused connections. Measure time to first byte for a small request and sustained throughput for a 256 KiB download. Report run count, median, range, failures, peak RAM on each processor, UART traffic and FPGA utilization. Test Ethernet with Wi-Fi disabled and Wi-Fi independently where available. Repeat with an invalid certificate, cancellation, timeout, controller restart where applicable and a successful follow-up request.

## 7. Decision process

1. Agree on the supported devices, mandatory requirements and resource limits.
2. Agree on criteria, weights and scoring thresholds before assigning ratings.
3. Collect independent scores with a short rationale and supporting measurements.
4. Publish the individual ratings and their spread for each product. As a starting proposal, use the median per criterion, investigate disagreements and test whether reasonable changes to weights or estimates reverse the ranking.
5. Review each product with the maintainers. Record the selected architecture or deferral and its rationale here.

## 8. Decision

Pending maintainer agreement. No architecture has been selected for any product.

## 9. Consequences and implementation plan

Once the decision is made, record the accepted trade-offs, limitations, dependencies, merge order, hardware validation plan, milestones and ownership.
