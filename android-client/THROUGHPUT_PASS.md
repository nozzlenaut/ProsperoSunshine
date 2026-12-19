# Prospero Remote 0.1.2 throughput pass

The Retroid Pocket G2 test at 960x540 / 30 FPS / requested 1 Mbps showed
17–22 incoming FPS, 0–12 output FPS, 3–35% missing units in observed frames,
no decoder input drops, and many audio underruns. These observations do not
establish where the packets were lost: Wi-Fi, the sender, the kernel, or the
receiver's previous assembly policy could all contribute.

## Design

- Separate the kernel UDP socket receive window from the Takion reliable
  control window. Request 2 MiB and log the actual OS-assigned value.
- Avoid heap allocation for synchronous media receive; reliable control and
  postponed packets still get owned storage. The protocol is unchanged.
- Retain a bounded three-slot video assembly window. Complete frames take
  the immediate path; missing or incomplete older frames get up to 12 ms
  after seeing a newer one, checked during packet arrival and receive idle
  ticks (10 ms granularity). Advance immediately if the sender is two
  frames ahead. Retain committed slots briefly for late parity accounting.
- PS4 delivers complete frames after a lost reference and sends a
  rate-limited corrupt-frame report, rather than adding a 1.5 s IDR gate
  that may not suit intra-refresh. Partial frames never reach the decoder.
  This can trade a brief visual artifact for avoiding a long freeze.
  PS5 retains the previous bounded random-access gate.
- Deliver redundant Opus frames before newer source frames so duplicate
  filtering does not prevent recovery. Prebuffer 45 ms of PCM after
  underrun, trim to 80 ms when backlog exceeds 120 ms, and keep a bounded
  32 KiB buffer.
- Distinguish missing whole frames, incomplete assembly, recovery skips,
  decoder rejection, late/reordered/rejected units and FEC recovery.
  Seen-frame loss is still an estimate at the assembly window boundary,
  not a router-level packet capture. Rejected units include duplicates.

## External design references

- Moonlight Common C, VideoStream.c and RtpVideoQueue.c: larger network
  buffers, short bounded receiver gaps, separate FEC and loss statistics.
  https://github.com/moonlight-stream/moonlight-common-c/tree/master/src
- Chiaki-ng, videoreceiver.c: keep corrupt-frame control notices and
  explicit reference recovery rather than treating a partial frame as valid.
  https://github.com/chiaki-ng/chiaki-ng/blob/main/lib/src/videoreceiver.c

These are design references, not a direct port of the GameStream protocol.

## Verification

Native regression cases exercise out-of-order delivery across rollover,
late parity accounting, a deadline with no extra video packet, missing
whole frames, redundant audio recovery, duplicates and audio rollover.
Local ASan/UBSan harness additionally verifies a large discontinuity
(using a stub FEC implementation and mocked recovery notification).
Actual FEC is covered by existing CI tests. Hardware playback and latency
remain unverified until the G2 test.
