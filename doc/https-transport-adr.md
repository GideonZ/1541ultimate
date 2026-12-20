# ADR — HTTPS transport architecture for Ultimate devices

**Status** · Proposed, open for discussion

**Decision** · Pending maintainer agreement

**Related work** · [Target 6 HTTPS](https://github.com/GideonZ/1541ultimate/pull/936) · [Hardware randomness](https://github.com/GideonZ/1541ultimate/pull/953) · [TLS sockets](https://github.com/GideonZ/1541ultimate/pull/1095)

## 1. Context

The goal is for C64 applications to access HTTPS services through the existing target 6 HTTP interface. For example, a program could request data from an HTTPS-only API by supplying its URL and let the firmware authenticate the server.

The open design questions concern network ownership, TLS performance, hardware compatibility and traffic between processors.

## 2. Decision to be made

Where should DNS, TCP and TLS run across the Ultimate product family? Which devices and network configurations must the first implementation support?

## 3. Mandatory requirements

- Preserve the existing HTTP interface and plain HTTP behavior.
- Authenticate the server, including its certificate chain, validity period and hostname. Require suitable time and entropy sources.
- Reject insecure fallback from HTTPS to HTTP.
- Bound operation and cleanup times, support cancellation and allow a subsequent request to succeed.
- Prevent reuse of stale sessions after a controller restart.
- Meet the agreed resource limits on each supported device.

An option must meet these requirements regardless of its weighted score. If a capability is essential for the agreed device scope, treat it as a requirement before scoring the remaining trade-offs.

## 4. Considered alternatives

| Option | DNS and TCP | TLS | Advantages | Challenges |
|---|---|---|---|---|
| A — ESP32 networking | ESP32 | ESP32 | Existing integration and fast controller cryptography | Wi-Fi only, separate network stack and controller dependency |
| B — Split architecture | Ultimate | ESP32 | Ultimate routing over Ethernet or Wi-Fi, with controller cryptography | Both HTTP bytes and TLS records cross the processor link. Session handling must coordinate both sides. |
| C — Native implementation | Ultimate | Ultimate | Unified network stack and potential support for devices without an ESP32 | Handshake latency, memory pressure and availability of suitable entropy on each device |

The source of randomness can be decided separately from the location of TLS. A common API could support different sources across products.

## 5. Proposed decision matrix

The structure, criteria and weights are open for discussion. Please suggest additions, removals or changes and explain which use case or constraint motivates each change. Scores are blank so contributors can assess the options independently.

| Criterion | Weight | A | B | C |
|---|---:|:---:|:---:|:---:|
| Handshake performance | 25% | — | — | — |
| Ethernet and Wi-Fi support | 20% | — | — | — |
| Cross-device compatibility | 15% | — | — | — |
| Interprocessor communication overhead | 15% | — | — | — |
| Implementation maturity | 15% | — | — | — |
| Memory requirements | 10% | — | — | — |
| **Weighted total** | **100%** | — | — | — |

Rate each option from 0 to 5, where 0 means no fit, 3 means workable and 5 means an excellent fit. Higher scores always indicate a better result, including lower overhead and lower memory use. Leave unknowns blank and identify the evidence needed. Calculate totals only when the ratings are complete.

**Score out of 100** = 20 × sum of (weight × rating) / sum of weights.

## 6. Available evidence

- **A** — The published draft passed host validation and CI. The reported HTTPS identity installation failure prevented end-to-end hardware validation.
- **B** — A local integration using JC's adapter passed host and loopback tests with a simulated controller. Physical Ethernet operation with Wi-Fi disabled remains unverified.
- **C** — [JC's hardware measurements](https://github.com/GideonZ/1541ultimate/pull/953#issuecomment-7705127642) show substantial handshake latency on the Ultimate CPUs. The controller and Ultimate tests used different TLS versions and configurations. A matched comparison should measure handshake time, peak RAM and traffic between processors.

[Gideon's architectural feedback](https://github.com/GideonZ/1541ultimate/pull/936#issuecomment-7877372677) highlights processor-link traffic and the need for local TLS on cartridges.

## 7. Decision process

1. Agree on the supported devices, mandatory requirements and resource limits.
2. Agree on criteria, weights and scoring thresholds before assigning ratings.
3. Collect independent scores with a short rationale and supporting measurements.
4. Compare the ratings, investigate disagreements and test whether reasonable changes in the assumptions would change the ranking.
5. Review the results with the maintainers and record the selected architecture and rationale here.

## 8. Decision

Pending maintainer agreement. No architecture has been selected.

## 9. Consequences and implementation plan

Once the decision is made, record the accepted trade-offs, limitations, dependencies, merge order, hardware validation plan, milestones and ownership.
