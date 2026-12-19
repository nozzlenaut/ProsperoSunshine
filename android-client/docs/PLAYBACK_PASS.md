# Prospero Remote 0.1.3 playback pass

On the Retroid Pocket G2, 0.1.2 delivered near 60 received and released
buffers/s at 720p60/15 Mbps, with no reported missing units or drops in
the test snapshots. 20 Mbps did not improve the experience. Small
stutters remained. These short samples do not establish end-to-end
latency, physical presentation FPS, or the cause of every stutter.

## Changes

- Leave the successful UDP/reassembly/FEC and compressed decode paths intact.
- Use timestamped MediaCodec output to smooth short ready-time fluctuations.
  A 4 ms re-anchor and 8 ms maximum future release timestamp limit deliberate
  delay; there is no extra software video frame queue. Large stalls or
  bursts re-anchor. Physical presentation still depends on the compositor,
  its refresh cadence, buffer availability, and the console's frame pacing.
- Request the stream frame rate as an Android native-window hint; the system
  may choose a seamless compatible refresh rate. Clear the hint on teardown.
- Replace audio chunk publication and separate accounting with a bounded
  wait-free SPSC PCM ring (one audio producer and one playback callback).
  Publish even partial chunks, preserve frame alignment, and discard
  old data only from the consumer. Startup/recovery thresholds increase
  from 45 ms to at most 90 ms after starvation and decrease after stable
  playback. Catch up gradually after a large burst instead of a large
  single PCM trim. Audio remains independent of video; this is not a
  measured audio/video clock synchronization implementation.
- The PS4 default unsaved 720p60 profile becomes 15 Mbps. Explicit global
  and console presets are preserved; PS5 and other resolutions retain
  their prior defaults.
- Add output-ready interval deviations, >1.5-frame ready gaps, pacing
  resyncs, mean scheduled hold, and audio recovery target to stats.
  These are arrival/ready metrics, not a physical display latency measurement.

## Tests
Host tests cover both target FPS values, jitter, bursts, stalls, bounded
pacing, immediate partial audio writes, wrap, frame alignment, overflow,
discard, reset, concurrent sequence integrity and adaptation limits.
The native protocol regression suite remains enabled in CI.
Real G2 playback and audio/visual latency require device testing.
