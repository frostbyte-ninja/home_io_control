# Issue #16 — pairing a device that is already paired

Findings from two hardware sessions (2026-08-10/11) against a Somfy Sunea io horizontal
awning, run on a Heltec WiFi LoRa32 V3.2 (SX1262) and a LilyGO/TTGO LoRa32 T3 v1.6.1
(SX1276). Written up because most of what the sessions established is protocol behaviour
that costs days to rediscover, and only a small part of it became code.

## The defect

An enrolled actuator **does not answer the plain `0x28` broadcast at all**. It answers only
the HMAC-authenticated `0x2A`, with a `0x2B` whose payload is byte-for-byte the layout of the
`0x29` the hub was waiting for. Three things had to go wrong together:

| # | Defect | Effect |
|---|---|---|
| 1 | Discovery sent `0x28` alone by default | An enrolled device was never asked a question it could answer |
| 2 | `classify_pairing_discovery_response()` accepted only `0x29`, classifying `0x2B` as `INVALID` | A complete device announcement — node ID, type, subtype, manufacturer — was discarded and reported as `invalid_response` with no YAML |
| 3 | `wait_for_discovery_response_()` collapsed the disposition to a bool and returned a literal `ACCEPT` | Fixing #2 alone changed nothing. Found on hardware, not in review: the first build still reported `invalid_response` with the `0x2B` plainly visible in the log |

The user-visible consequence is the one in the issue report: once a device has completed
pairing even once — including an attempt that *reported* `key_exchange_failed` — every later
attempt looks like a total failure, and the advisor points at the antenna.

## How a device answers discovery

| Device state | `0x28` | `0x2A` (HMAC under the hub's key) |
|---|---|---|
| No key, not linked to a controller | `0x29` | no — it cannot verify the HMAC without a key |
| Holds **this** hub's key | **silent** | `0x2B` |
| Holds a **foreign** key | silent | silent |

The two response payloads are identical in layout. Captured from the same actuator, before
and after it was enrolled:

```
0x29 (unenrolled):  D1 00 D1 D4 FF B5 9D AE 29 04 00 B5 9D AE 02 DC 08 7D
0x2B (enrolled):    D1 00 D1 D4 FF B5 9D AE 2B 04 00 B5 9D AE 02 CC 81 8B
                                          ↑↑                          ↑↑↑↑↑
                                       command                         CRC
```

`parse_device_from_discovery()` therefore handles either one unchanged.

**A valid `0x2B` is proof the device holds this hub's system key.** Control run: the hub was
reflashed with its `system_key` replaced by `0F0F…0F`, everything else identical, and the
same enrolled actuator drew `heard=0` across three `0x2A` probes. Eight minutes earlier,
under the real key, one `0x2A` had drawn a `0x2B` in 447 ms. That is what makes it safe to
skip the key exchange on that path — and the key exchange is not merely redundant there, it
is the step that fails, because an enrolled device refuses a fresh key transfer.

Measured across ~45 discovery attempts on both chips: the enrolled actuator never answered a
single `0x28`.

### Aside: the software PHY's waveform is conformant

Established while chasing a different theory, and worth recording because nothing else in
this project checks it. With the SX1262 board acting as hub and an SX1276 board in the same
room flashed as a passive monitor, the SX1276 — in hardware IoHomeOn mode, CRC checking
enabled — decoded the SX1262's `0x28`, `0x2A` and `0x2E` frames verbatim.

So the SX1262's software reproduction of the io-homecontrol waveform (preamble, sync word,
line coding, CRC) is accepted by a hardware protocol receiver. Whatever explains the
SX1262's higher discovery miss rate, it is not malformed transmission.

## What the manufacturer's handbook says

Somfy's dealer handbook (*io-homecontrol Handbuch für den Fachhandwerker*, §9.2 "Externer
AutoScan", p. 111) describes exactly what `discover_and_pair()` performs:

> Zeigt alle io Antriebe / io Empfänger an, die noch nicht mit dem Funksender verknüpft sind
> und noch keinen oder den gleichen Sicherheitsschlüssel besitzen.
>
> **Hinweis: Führen Sie vor dem Externen AutoScan eine doppelte Spannungsunterbrechung
> durch!**  `ca. 3s aus | ca. 10s ein | ca. 3s aus | ein`

Two consequences:

1. **The precondition is a double power interruption, not the PROG button.** PROG belongs to
   the *1W transmitter* enrolment path — a different mechanism. It does not open a 2W
   discovery window.
2. **"noch keinen oder den gleichen Sicherheitsschlüssel"** is the manufacturer stating the
   table above. A device carrying a foreign key is invisible to discovery by design, not
   rejected — it simply never answers.

## AutoScan preconditions, measured

A second factory reset was run deliberately and instrumented at three points, with the
actuator re-commissioned through a 1W remote and **stopped before the PROG press**:

| End limits | Double power interruption | Result |
|---|---|---|
| no | yes | silent |
| **yes** | no | silent |
| **yes** | **yes** | `outcome=paired` in 6122 ms |

**Both conditions are necessary, neither is sufficient, and PROG is not involved.** The
metered confirmation run returning to 40.6 W in the third row independently confirms the end
limits took — the same measurement read 0.0 W in the first.

**The scan window stays open at least 60 s.** The first run pressed 8 s after power returned;
the second started at 60 s on the reasoning that a success there is worth more than a success
at 8 s, and a failure costs only one power cycle. It paired at 60 s, so that is a lower
bound, not the limit.

One caveat on the "no transmitter" claim: the remote had been in Lernbereitschaft during
commissioning. The second run put five minutes and two further power interruptions between
commissioning and the scan and still paired, but "no transmitter" and "transmitter that was
temporarily in learn mode" are not cleanly separated here. What is certain is that no PROG
press occurred between the reset and either pairing.

### The fresh pairing path

```
TX DISCOVER_REQ    C8 00 00 00 3B D1 D4 FF 28
RX DISCOVER_RESP   D1 00 D1 D4 FF FD CD C6 29 04 00 FD CD C6 02 DC    on CH1
TX KEY_INIT        48 20 FD CD C6 D1 D4 FF 31
RX CHALLENGE_REQ   0E 00 D1 D4 FF FD CD C6 3C 27 A1 9E B2 45 BB
TX KEY_TRANSFER    18 20 FD CD C6 D1 D4 FF 32 [16 bytes masked]
RX KEY_CONFIRM     88 00 D1 D4 FF FD CD C6 33          ← 50 ms after the transfer
TX SET_CONFIG1     4D 20 FD CD C6 D1 D4 FF 6F E0 10 0A 08 00
RX ERROR_RESP      89 00 D1 D4 FF FD CD C6 FE 08       best-effort, still `paired`
```

Key exchange complete in 306 ms. `SET_CONFIG1` is refused by this device; pairing still
reports `paired` because phase 3 is best-effort, which is the right call.

On one run the `0x32` needed **three transmissions** before the `0x33` came back. With
`pairing_key_exchange_retries` at 1 that attempt would have reported `key_exchange_failed`
on a pairing that in fact completed — the issue #16 symptom exactly. The retry loop is
load-bearing. The obvious suspect was the SX1276's 12-byte response preamble; tested via
`0x3D`, which uses the same preamble, twelve commands at 12 drew 14 transmissions and twelve
at 64 drew 13. Noise. `0x32` itself only occurs during a fresh pairing, so it stays
unexplained.

## Factory reset

From §5.15 (Sunea io) and §3.11 (Oximo io), which adds *"Keine bidirektionalen (2W) Sender
verwenden!"*:

```
ca. 3s aus | ca. 10s ein | ca. 3s aus | ein      double power interruption
→ ca. 5s Bewegung                                confirmation run
PROG-Taste drücken bis:                          hold, do not tap
   1. Auf-/Abbewegung nach 2 s
   2. Auf-/Abbewegung nach 5 s                   ← the reset completes here
```

**PROG must be held through the second jog.** A short press produces only the first and
leaves the device in a state matching none of the handbook's five documented situations.

**The confirmation run is conditional.** *"Befindet sich der Sunea io in der oberen bzw.
unteren Endlage, bestätigt er die doppelte Spannungsunterbrechung mit einer kurzen
Auf-/Abbewegung."* It happens when the motor stands *at* an end position, not merely when
limits exist — so a power meter stops being a liveness check exactly where the device becomes
hardest to read.

A completed reset is verifiable on two independent axes, which is worth doing before
interpreting any silence that follows:

| | Before | After |
|---|---|---|
| Confirmation run (metered) | 27.6 W / 40.6 W | **0.0 W** |
| `0x2A` → `0x2B` | answered | **silent** |

**Every reset renames the actuator.** The same physical motor has been `6ED52F`, `B59DAE`,
`FDCDC6` and `A62D0F`.

Changing the *hub's* identity does not achieve the same thing: given a fresh node ID and a
fresh system key, all nine discovery transmissions still drew `heard=0`. "I am paired" is a
state of the device, not a per-controller filter.

`CMD_ONEWAY_REMOVE` (0x39) is defined in
[proto_constants.h](../components/home_io_control/proto_constants.h) but never built or
dispatched, and documented as the *1W* remove. Untested against a 2W controller.

## What a reset leaves behind

Since a reset renames the device, any `io_device_id` in YAML is silently stale afterwards.
Measured by running the live and the dead ID side by side on one hub:

| | live | renamed away |
|---|---|---|
| Cover entity | OPEN, position 100%, IDLE | **OPEN, position 100%, IDLE** |
| RSSI | −25 dBm | `nan` |
| Last Contact | 200 s | `nan` |
| Exchange Failures | 0 | 7 and climbing |
| Device Name | `SUNEA io` | empty |
| **Active Issue** | empty | **empty** |

**The two are indistinguishable on the entity a user actually looks at.** The dead device
reports a confident position it cannot know — the optimistic state — while every command
fails. The logs are good (`Exchange failed … stage=wait_first_timeout tries=3
saw_challenge=0`, then a poll backoff); nothing reaches the dashboard.

`Active Issue` being empty is correct for that sensor: it publishes `last_result_code`, which
only a `CMD_ERROR_RESP` sets, and a device that no longer exists never sends one. The gap is
that **no user-facing signal exists for "this device does not answer at all"**.

## Reliability of the fixed build

Every run is one press of Discover & Pair, no human intervention, actuator ~40 cm away.

| Chip | Commands | wait | hop | Result |
|---|---|---|---|---|
| SX1262 | `0x2A`, **no** preamble fix | 5000 | 200 | 1/6 |
| SX1262 | `0x2A` | 5000 | 200 | 4/6 |
| SX1262 | `0x28,0x2A,0x2E` | 5000 | 200 | 5/6 |
| SX1262 | `0x28,0x2A` | 5000 | 200 | 4/6, then 5/8 |
| SX1262 | `0x28,0x2A` | 5000 | **50** | 6/8 |
| SX1262 | `0x28,0x2A` — stock | 2000 | 200 | 6/8, 7.9–13.1 s per run |
| SX1276 | `0x28,0x2A` — stock | 2000 | 5 | **5/5**, 8.0–8.7 s per run |

Every success carried the correct node ID, type, subtype and a complete YAML snippet.

- **The device answers on the first, second or third `0x2A`, never on `0x28`.** Attempt counts
  cluster at 4–6 with the stock list, i.e. after the three `0x28` tries are exhausted.
  `PAIRING_DISCOVERY_MAX_ATTEMPTS` = 3 is doing real work; raising it is the obvious lever if
  the residual failure rate matters.
- **The reply never arrives on the channel the request went out on.** Requests go out on CH2
  (868.95); replies came back on CH1 (868.25) and CH3 (869.85), roughly evenly. Hopping during
  the discovery wait is load-bearing, and a channel-pinned witness will miss the answer.
- **The failures are missed answers, not misclassification.** Every failed run shows the `0x2A`
  transmitted and no frame from the device on any channel. Non-zero `heard` was foreign
  traffic, never a rejected `0x2B`.
- **The SX1276 did not miss one**, always answering on the first `0x2A`. n=5 makes that
  suggestive rather than settled, but it points at the SX1262's receive path rather than at
  the actuator — a duty-cycled receiver in the device would cost the SX1276 answers too.

Two knobs that did **not** move the SX1262 number, recorded so nobody re-runs them:
`sx1262_discovery_hop_slice_ms` 200 → 50 (3.3 → 13 channel sweeps per window) gave 5/8 → 6/8,
and `pairing_discovery_wait_ms` 5000 → 2000 — a 2.5× *reduction* in listening time — also gave
5/8 → 6/8. Both within noise, and the second is the wrong direction for a "not listening long
enough" explanation. The remaining suspects are the software PHY's sensitivity and its TX→RX
turnaround. Undiagnosed.

The first press after a reboot failed in both series where one was measured, twice with
`heard=0` — not even the foreign traffic that is otherwise constant on this band. Untested
guess: the receiver has not settled.

**A methodological note that cost a published table:** an overridden tuning value is invisible
in the pairing log, which prints outcomes and not the configuration that produced them. A
series recorded as "stock defaults" had in fact been running `pairing_discovery_wait_ms: 5000`
from a line in the board's YAML package, caught only by comparing transmit spacing between two
boards. Check a "default" against the merged config, not against memory.

## Hypotheses that did not survive

Recorded because each cost real time, and a future reader will otherwise re-derive them.

| Hypothesis | Verdict |
|---|---|
| The device never sends a `0x33` | **Dead.** It sends one, 46–50 ms after the key transfer. |
| `PAIRING_KEY_CONFIRM_TIMEOUT_MS` (500 ms) is too short, since the handbook says 2W confirmations are delayed | **Dead.** 46 ms is an order of magnitude inside the window; the handbook's delay refers to the motor's visible acknowledgement, not the protocol frame. |
| A device declaring a 40 s turnaround needs a longer discovery window | **Dead, and circular.** The ATT class is read *out of* the discovery response, so it cannot govern waiting for that response. Measured `0x29` latency: 304–1139 ms. Raising the window to 5000 ms changed nothing. |
| The device filters us by controller node ID | **Dead.** A fresh node ID *and* a fresh system key drew `heard=0` across all nine discovery transmissions. |
| A double power interruption invalidates a transferred key | **Dead.** One `IDENTIFY` drew `FE 05` after an interruption, but the same actuator later completed a full authenticated exchange and reported its position after further interruptions and a night powered down. The `IDENTIFY` had drawn its error with no `0x3C` challenge in between, where the accepted `EXECUTE` performs the handshake — so `FE 05` there reads closer to "not authenticated this way" than "wrong key". `RESULT_WRONG_SYSTEMKEY` is this project's own label for the code; no specification for it has been found. |
| The missing `0x2C` discovery-confirm step causes the refusal | **Unproven, and its motivation is doubtful.** It rested on reading `0x80` as "not enrolled", which the next row inverts. See "The 0x2C gap" below — the step is real, but it does not explain this failure. |
| `0x80` on a key transfer means "not enrolled" | **Inverted.** The evidence points at "already enrolled": the device answered `0x28` before the transfer, held this hub's key after it, and the only transfer in between drew `FE 80`. No specification found — this is a chain of inference, not a decode. |
| The original report is an RF or preamble problem | **Ruled out for that device.** In the field log behind the issue, the actuator answered discovery, issued its own `0x3C` challenge, and returned `FE 80` to the key transfer **~27 ms later**. A frame answered in 27 ms was received and actively refused, not missed. Worth keeping in view: the preamble unit bug is real and helps here, but it is not what the original reporter hit. |

### The 0x2C gap

This hub sends `0x28 → 0x29 → 0x31 → 0x3C → 0x32 → 0x33`. A real controller does not: the
capture in `tests/corpus/captures/velux_kux100/pairing_full.yaml` — a KLR200 driving a KUX100
through a complete successful pairing, sniffed at the radio pins — sends

```
0x28 → 0x29 → 0x2C → 0x2D → 0x31 → 0x3C → 0x32 → 0x33
```

with the discovery-confirm frame `48 10 38 ED A1 43 8D 43 2C` (no payload, START set, END
clear). So `0x2C`/`0x2D` is a real enrolment step this component skips.

**But it is not universally required.** `tests/corpus/captures/somfy_dimmer/pairing_full.yaml`
is a successful pairing by this component, and it runs
`0x28 → 0x29 → 0x31 → 0x3C → 0x32 → 0x33 → 0x6F` — straight from discovery to key init, no
`0x2C` anywhere. Two captures in this repo, two different sequences, both working. So the
step is device-family-dependent, and switching it on by default would change a flow that has
real successful-pairing evidence behind it.

It was implemented once behind a tuning knob and then dropped, because the reasoning for it
was the inverted `0x80` reading above and the knob changed nothing in practice. Anyone
revisiting it on a correct premise should note one detail from the Velux capture: its CTRL1
is `0x10` (ACK), where every pairing frame this project emits uses `0x20` (LOW_POWER) —
`init_frame()` never sets ACK outbound, deliberately. Which of the two the device actually
cares about is untested.

## Remaining work

1. **Verify after an apparent key-exchange failure.** Send a `0x2A` and see whether the device
   answers. If it does, the key is installed and pairing actually succeeded, and reporting
   `key_exchange_failed` throws away a working configuration. The stock default makes this far
   less likely to be reached, but it is not closed.
2. **Treat `FE 80` on a key transfer as success rather than failure** — that is closer to
   success than to failure, and it currently registers nothing.
3. **Surface unreachability to the user.** Mark the entity unavailable after N consecutive
   timeouts, or widen `Active Issue` beyond `CMD_ERROR_RESP` reasons to cover "no response".
   Today a factory-reset device presents as a healthy cover reporting a position it cannot
   know.
4. **Warn that a factory reset renames the device.** `io_device_id` is stale afterwards and
   nothing in the current output says so.
5. **Rename `PAIRING_ERROR_NOT_ENROLLED`** to reflect "already enrolled", and fix the log text
   that tells the user to check the `0x2C` step.
6. **Act on `FE 05`** instead of only decoding it.
