# High-priority source fixes (R05–R11)

Baseline: critical reliability checkpoint `5993880e51500a8295183220d99f89df1bfaa260`. All changes are inside the Android client; the original Sunshine PS4 host and PS4 build workflows are untouched.

**Status:** three source passes, static checks only. No Android build, native test execution, APK, console modification, or hardware test. The target remains the PS4 Slim 14.02 and Retroid Pocket G2, using native Remote Play.

## Pass 1 — pairing and controller input (R05–R07)

- PS4 8+ and direct LAN IP are the initial registration choices; discovery-selected PS5s are passed to the form as PS5. Validate an actual eight-digit local pairing PIN and an actual eight-byte account ID (Base64 or explicitly prefixed unsigned decimal/hex, converted little endian). No invented account IDs, credential or PIN bypass, or firmware claims. A failed attempt clears the PIN when returning to the form; the user must obtain a fresh PIN.
- Distinguish discovery, request-connect, response, PIN/account/protocol rejection and save failure using the native stage/reason logs. Bound registration connect/search/response and send waits, handle partial TCP sends, bound HTTP-header reads across fragments, avoid logging decrypted pairing keys, and preserve the existing registered-host row ID when re-pairing. Native registration cleanup joins off the UI thread.
- Unswallow digital trigger updates; combine key and hat D-pad states without duplicate identical publications; select the advertised right-stick axis pair and trigger alternatives, normalize against device ranges and flats, guard non-finite input. Track physical devices separately and clear state when a device disappears or the window loses focus.
- Coalesce sensor-only publications around 16 ms while button edges remain immediate. Motion is off by default for new preference sets (existing explicit selections retained); provide an optional quaternion re-center button and adjust opposite orientations. Hardware axis choice, dead-zone feel, physical sensor axes and calibration still require G2/DS4 validation.

## Pass 2 — media path, recovery and measurements (R08/R09/R11)

- Enumerate a hardware decoder advertising low-latency support for the requested codec/size/rate, configure the supported mode, then fall back to generic codec selection if necessary. Use complete access units, an input-size hint with a final no-hint fallback, a 5 ms input wait, and monotonic timestamps. Report oversized or rejected inputs instead of splitting compressed frames into unflagged fragments.
- Do not forward known incomplete FEC-failed frames. Request recovery for missing/corrupt frames; for recognized Annex-B framing gate dependent frames until AVC IDR/HEVC random access, with a 1.5-second complete-frame fallback for intra-refresh/unknown console behavior. Rate-limit recovery notices to 500 ms. Maintain the existing congestion feedback and correct sequence wrap, synchronization and recent duplicate accounting.
- Receiver counters cover observed frames, missing/dropped frames, FEC-repaired frames, accepted video payload bytes and lost units in observed frames. Decoder output counts are buffers released for rendering, **not** measured display refresh; decoder delay is approximate submit-to-output time, not input-to-photon latency. RTT is the measured startup Senkusha RTT only if successful, never the fallback estimate. No ongoing RTT probe is added.
- Reduce PCM storage to 16 KiB (~85 ms for stereo 48 kHz/I16 at capacity), trim only excess backlog on the consumer side (60 ms threshold, 40 ms target), count underruns/overruns/trim/route errors instead of logging underruns on the real-time callback, and rate-limit at most three audio stream reopen attempts. These thresholds are starting policies, not validated latency improvements.
- Extend the portable test suite with oversized HTTP header protection, AVC/HEVC random-access detection (including short/unknown framing), sequence wrap and duplicate accounting. Tests are not run.

## Pass 3 — integration, profiles and rumble (R09–R11)

- Optional live stats overlay: incoming/output FPS, requested bitrate/codec/FPS, accepted video payload throughput, negotiated resolution, seen-frame unit loss, FEC/drop counts, approximate codec delay/input wait, initial measured RTT and audio queue/underrun/overrun/route data. Sample on the serialized session worker, not the UI or receive thread. Stats do not represent end-to-end latency or physical FPS.
- Reconnect at most twice during a foreground session after an established stream explicitly disconnects; allow certain subsequent connection failures during recovery. Never auto-retry authentication, protocol-version, console shutdown or generic unknown failures.
- Registered console's menu includes a persisted per-MAC stream profile (resolution, 30/60 FPS, codec, bitrate 1000–50000 kbps or auto), with reset to global defaults. PS4 forces H.264 and initially caps inherited automatic settings at 5 Mbps or the smaller preset; manually saved profiles/global bitrate overrides are honored. PS5 retains HEVC choices. Profiles live in local preferences; backup/export integration is a future task.
- Prefer the current compatible controller's vibrator, individually controlling the first two exposed vibrator IDs when available; Android does not identify their physical low/high motor roles, which must be verified on devices. Fall back to a single motor/device vibrator, use bounded 300 ms pulses and cancel on pause, focus/device loss or disconnect. Preserve restored touch-control fragment attachment without accessing an uninitialized ViewModel.

## Test gates and remaining limitations

1. Compile the Android app and run portable tests under sanitizers, then verify real local PS4 14.02 pairing with the console's legitimate PIN and account ID. Registration protocol support is not proven by source changes.
2. Exercise every G2/DS4 button, axes, digital/analog triggers, key/hat diagonals, controller unplugging, both orientations and motion recenter. Check independent rumble mapping and sustained effects; the bounded rumble pulse may need tuning.
3. Compare 720p60 at 2/3/5 Mbps and 540p60/720p30 on the same Wi-Fi with stats visible. Validate codec capability/fallback, oversized encoder access units, recovery behavior under loss/intra-refresh, and actual audio continuity with different devices/routes. Tune recovery and PCM policy only after measurements; no claim of increased FPS or reduced end-to-end latency.
4. Exercise repeated background/foreground, session replacements, intentional disconnect, transient Wi-Fi failure and audio route changes for races or resource leaks. Test pairing re-registration, existing manual host mappings and settings persistence.
5. R12–R14 (UX polish, credentials/exports, build/signing/release) remain open. No wholesale upstream Chiaki-ng merge was performed; compare individual protocol changes after a working hardware baseline.
