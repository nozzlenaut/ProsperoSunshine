# Critical reliability fixes (three source-review passes)

Baseline: upstream Chiaki-Up `86e38bfba0c942da2a05b2e1e175f53dbfad0cc4`. Changes are isolated to the Android Remote Play client; the existing PS4 Sunshine host and PS4 build workflow are untouched.

**Status:** source edits and static review only. No compilation, APK, test execution, or hardware validation has been performed.

## Pass 1 — R01/R02: decoder and audio lifecycle

- Separate codec lifetime serialization from input access; mark shutdown, detach the codec, join the output thread, then stop/delete the codec. Output dequeue uses finite polling rather than an unbounded EOS wait. Release native window references and handle unsuccessful initialization.
- Guard failed Oboe opens/starts; try shared mode if exclusive fails, and continue without sound if neither works. Validate PCM bounds and fail safely when an input packet cannot be queued. Preserve the existing Opus initialization packets.

## Pass 2 — R03: frame assembly and receiver safety

- Reject invalid dimensions, out-of-range indexes, invalid data pointers/lengths and allocation overflow. Failed frame allocation invalidates prior state. Use the actual FEC count, track received vs. repaired units separately, flush at most once and zero decoder padding.
- Respect allocation/ingestion and video callback failures; order profile headers after the previous frame and do not submit an empty frame. Keep the existing partially corrupt-frame forwarding policy for nonempty frames pending separate loss-recovery work.
- Add portable regression cases for exact array bounds, invalid/rejected frame state, duplicate/late units, empty bitrate statistics and recovered FEC padding. Tests are **not run**.

## Pass 3 — R04: session ownership

- Serialize native session creation, input, PIN and teardown on one worker rather than the Android UI thread. Gate starts on a valid SurfaceView surface and check both decoder and native session start results. Avoid joining a thread that never started, and close the actual session from ViewModel teardown.
- Filter events and pending work by a session generation, refresh controller state when established, and detach the obsolete SurfaceView callback. Stop/restart the session if its surface is replaced; do not release a holder-owned Surface.
- A failed native join deliberately avoids freeing potentially live memory. Surface destruction during background teardown and vendor MediaCodec/Oboe behavior still require device validation.

## Before calling these issues closed

1. Build the Android APK and run the portable regression suite, including ASan/UBSan. Add fault-injected allocation failure coverage.
2. Test 20 connect/disconnect cycles, interrupted starts, rapid background/foreground, rotation/screen lock, and audio route changes on the G2; check for hangs or leaked resources.
3. Verify legal local pairing and actual gameplay on the PS4 Slim running 14.02. No claim about PS4 compatibility, input latency, frame consistency or throughput is made yet.

R05 onward (registration, controller mapping, sensor coalescing, decoder tuning, network/loss recovery and per-console profiles) remains future work. No authentication, firmware, or console capture changes were made.
