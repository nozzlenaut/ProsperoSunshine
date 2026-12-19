# ProsperoSunshine for PS4

A native, Sunshine-compatible game-stream host for the **PlayStation 4**. Add your console to Moonlight and stream the
PS4 screen, game audio and a controller over your LAN.

> **This is a separate PS4 port of [ProsperoSunshine](https://github.com/Darkatek7/ProsperoSunshine).** The original
> project, by [Darkatek7](https://github.com/Darkatek7), is a PS5 host; this fork adapts it to the PS4 and is maintained
> here. **Report PS4 problems on this repository's issue tracker, not upstream** — the upstream author has no PS4 and
> can't test or support the port.

> **Status: 0.1.0 — experimental, but working for everyday streaming.** Picture, game audio and one controller work end to end
> with Moonlight over the LAN. Confirmed on a **PS4 Pro (14.00)** and fat PS4s on **13.52** and **9.00**. Other firmware
> may work but is untested: the host runs on any firmware whose kernel-layout scan
> matches and warns, on the screen and in the log, when the firmware is untested — because it patches the kernel, an
> untested one may be unstable.

## Firmware compatibility

| Firmware | Support |
| --- | --- |
| **14.00** | ✅ Confirmed |
| **13.52** | ✅ Confirmed |
| **9.00** | ✅ Confirmed |
| All others | ⚠️ Experimental — the host runs if its kernel-layout scan matches, but may be unstable |

Firmware newer than 14.00 is untested — support there depends on the kernel offsets in the SDK (see
[Building from source](#building-from-source)).

## What works

- **Video:** the PS4 screen at **720p60, H.264** (no HEVC, HDR or 1080p/4K), captured through the console's own
  Remote Play encoder.
- **Audio:** game audio in **stereo** at 48 kHz, through Sunshine's Opus path.
- **Input:** **one** virtual DualShock 4 for the Moonlight gamepad, including its **motion sensors** —
  accelerometer and gyro — when the Moonlight client sends them.
- **Reconnect:** disconnect and reconnect without reloading the payload — the capture is held warm across streams and a
  keyframe is resent, so reconnects are quick.
- **App list:** a single **"PS4 Screen"** app with its own cover art.

## How it works

Like upstream ProsperoSunshine, this builds [Sunshine](https://github.com/LizardByte/Sunshine) (a pinned commit with
small, documented patches) for the console and replaces the parts that talk to PC hardware. The PS4 screen capture is
driven through **PBS (PlayStation Broadcast System)**: the host attaches to the console's SceRemotePlay service with a
ptrace technique and reads the H.264 frames its encoder produces. Build and architecture notes are in `CLAUDE.md` and
`docs/`.

## Requirements

- A **PS4** with a homebrew environment — an **ELF loader** (for example GoldHEN's BinLoader on TCP 9090) and, for file
  transfer, an FTP server (GoldHEN's FTP on TCP 2121).
- **Firmware:** see [Firmware compatibility](#firmware-compatibility) above — 14.00 and 13.52 are confirmed, everything
  else is experimental and warned about, not blocked.
- A wired or good wireless LAN, and a Moonlight client on the same network.

> The PS5 settings app (`PPSA47989`) and the PS5 web page are **not** used on the PS4 — install and control are by the
> ELF and the console-local pairing page below.

## Install

Send `prospero_sunshine_ps4.elf` (from a release, or `out/ps4/` after building) to your ELF loader. With GoldHEN's
BinLoader on TCP 9090:

```sh
cat prospero_sunshine_ps4.elf > /dev/tcp/<console-ip>/9090
```

The host keeps its state — identity, paired clients, `sunshine.conf` — in `/data/prosperosunshine/`. When it starts it
shows a notification on the console telling you it is up and where to pair. To replace a running host, stop it first
("Stop host" on the pairing page): a second ELF cannot bind the ports and exits, leaving the old host running.

### One-click updates from Windows (experimental branch)

Download **ProsperoSunshine-PS4-Updater.exe** once from the most recent
[PS4 experimental prerelease](https://github.com/nozzlenaut/ProsperoSunshine/releases).
Enable GoldHEN's BinLoader (TCP 9090), open the updater on a Windows PC on the
same LAN, enter the PS4's IP address, and click **Update / Start**.

The updater selects the newest successfully published build of this branch,
downloads its ELF and SHA-256 checksum over GitHub HTTPS, verifies the file,
and stops and reloads the host over the LAN. It remembers your console IP and
keeps each verified download in `~/ProsperoSunshine/builds/`. No USB drive,
PS4 Internet access, or GitHub login is required. Existing pairing and
configuration files are left alone. The updater does not update GoldHEN or
console firmware. Active streams will end during an update.

For automatic stopping of a running host, enable the `pin_lan` option described
below on a trusted LAN. Otherwise stop the host from the PS4's own browser first;
the updater can still start the new build. The updater waits for the previous
host's shutdown watchdog before sending a new payload and checks the new build
ID when the LAN pairing page is available. If the page is console-only, it can
only verify that the GameStream ports are online. Do not run two updater
instances against the same console.

The Windows executable is unsigned and experimental. If Windows warns about
it, verify the source and build in this repository before proceeding. To run
the same source directly with Python 3 and Tk:

```sh
python scripts/ps4_updater.py
```

## Pairing

By default the pairing page is reachable **only on the console itself** (bound to loopback), so no one else on the network
can pair or stop the host:

1. In Moonlight, add the console by its IP and start pairing — Moonlight shows a PIN.
2. In the **PS4's own web browser**, open `http://127.0.0.1:47990` and enter that PIN.

To pair from another device on the LAN instead — and to let `scripts/ps4_deploy.sh` stop the host remotely — create an
empty file `/data/prosperosunshine/pin_lan`. The pairing page then listens on the LAN and its address is shown in the
start-up notification. Treat this as a development / trusted-network option: anyone on the LAN can then pair or stop the
host.

## Streaming

Pick **"PS4 Screen"** in Moonlight and start. You get 720p60 H.264, stereo game audio and one controller. Disconnect and
reconnect as you like — the host holds the capture warm, so reconnecting is quick and never needs the payload reloaded.

## Wi-Fi troubleshooting (PS4 experimental branch)

Video packets are paced on local networks as well as remote paths, with smaller bursts and a 25 Mbit/s wire safety limit. For a first test, set Moonlight to 720p60 and 1 Mbps **before** starting a fresh host. The PBS encoder keeps its original bitrate setting during warm reconnects; a full console reboot and payload reload is the safest way to apply a new bitrate. `pbs_capture.log` reports the configured bitrate and measured H.264 output; `sunshine.log` reports outgoing datagrams accepted by the local socket and local drops/retries every five seconds while streaming. Socket acceptance is not proof of client delivery. The PS4 sender caps deadline-driven catch-up to twice its normal pace rather than reverting to an unlimited burst for an already-late frame. Audio timing also rebases after a scheduler stall. Warm reconnects keep the capture report open until the underlying daemon is actually released, and capture ring overruns require a fresh IDR before forwarding deltas. This experimental branch also bounds outstanding live H.264 frames to six, recovers from discarded deltas only at a new IDR, drains cached video after a warm reconnect, and uses one parity packet instead of two for single-packet frames. Larger frames keep their original FEC. At the very lowest bitrates this lowers packet overhead, at the cost of less loss tolerance for tiny frames; if a warm backlog cannot be drained within five seconds, reconnect or restart the host.

### Measuring Wi-Fi performance

Start with Moonlight at 720p60 and 1 Mbps, then try 3 Mbps and 5 Mbps.
Disconnect Moonlight before reloading the host; in Windows updater 1.2,
check **Restart even when up to date** to apply the next client's bitrate.
Leave the build number blank for the latest release, or enter a recent
published build number (such as 16) for comparison or rollback.
Warm reconnects still keep the native encoder's previous bitrate.

The PS4 sender now aligns its planned rate with the 25 Mbit/s wire limit
and rebases overdue in-frame packet schedules after scheduler stalls
instead of dumping queued batches at once. This favors smoother traffic
over maximum catch-up speed. The capture wrapper skips unused exported
PBS metadata copies, and the game-audio bridge uses fixed circular storage
instead of repeatedly moving the samples in memory.

Alongside the existing queue and UDP metrics, `sunshine.log` reports capture
read-gap average, p95 (upper-bound estimate), maximum, short/long gaps,
IDR count and largest frame size every five seconds. These measure timing at
the host's read boundary, not native encoder PTS, client rendering or network RTT.
Use them together with Moonlight's performance overlay to isolate stutter.

### Game-launch diagnostics

If a game exits as Moonlight disconnects, first try launching that same game
with the host fully stopped (disconnecting alone holds native capture warm).
Then try launching the game before connecting Moonlight. A PS4 game launch
failure is not necessarily a network issue: this host streams the console's
screen and does not launch or close PS4 games itself.

Short video pauses now have an eight-second no-progress limit. Once video
resumes after a long pause, the live queue waits for a fresh IDR. Native read
errors still stop the stream immediately, with the original error recorded
in both logs. Repeated native audio read errors are avoided by falling
back to silence until a cold capture starts.

For isolation, create any of these empty files in `/data/prosperosunshine/`
(over FTP, for example), then fully stop/restart the host:

- `no_game_audio`: no native audio capture; Moonlight receives silence.
- `no_pad_motion`: no motion-sensor requests/injection; buttons/sticks work.
- `no_virtual_pad`: no virtual DualShock 4; use a physical PS4 controller.

Test one at a time. Remove the file(s) and restart the host to restore the
normal behavior. Restart is important because the native audio channel and
virtual pad can otherwise be held from the previous session. These modes
are diagnostic, not confirmed fixes for a native game-launch crash.
The host now explicitly releases input/app resources before exit and reports
an incomplete native release instead of claiming a clean shutdown. It allows
up to 25 seconds for shutdown. An uncertain previous capture is not blindly
reset unless PBS can verify that its native owner has been replaced. If the
console displays a cleanup-incomplete warning, reboot before reloading the
host; another payload load cannot safely reclaim an uncertain native owner.
After a reproducible crash, collect `pbs_capture.log`, `sunshine.log` and
`host_diag.log` before repeating tests so the failure is not overwritten.

## Known limits

- **The console's own Remote Play does not work while the host runs.** The host holds the SceRemotePlay service for
  capture; it frees it again when the host stops.
- **One device at a time.** The PS4 has a single capture channel and one virtual pad, so a second device that tries to
  join a running stream is refused.
- **720p60, H.264 only** — no HEVC, HDR, 1080p/4K or the per-request resolution modes of the PS5 host.
- **Stereo game audio only** — no surround.
- **One controller**; no keyboard/mouse, no per-device profiles, no web page and no internet/UPnP streaming. Those are
  PS5-only features of upstream and are not part of this port.
- **Motion is raw accelerometer and gyro only** — no fused orientation (Moonlight does not send one). It also depends on
  the client forwarding motion: a sensor-capable controller (for example a DualShock 4 or DualSense over Bluetooth), or
  the client device's own sensors (a phone). The touchpad is not forwarded.
- **Untested firmware is experimental.** The host attaches on any firmware whose layout scan matches and warns when it is
  untested; because PBS patches the kernel, an untested firmware may be unstable.

## Building from source

Built with the [ps4-payload-dev SDK](https://github.com/ps4-payload-dev/sdk). It was built from source for firmware
14.00 support; newer kernel offsets land in that SDK over time, so pulling and rebuilding it may extend support past
14.00. With the SDK's toolchain environment set up:

```sh
PROSPERO_TARGET=ps4 bash scripts/build.sh   # -> out/ps4/prospero_sunshine_ps4.elf
bash scripts/test.sh                         # portable unit tests
```

`CLAUDE.md` has the full build, test and deploy notes.

### Deploying to a console

`scripts/ps4_deploy.sh` stops a running host (via the pairing page's `/api/quit`), sends the new ELF to the loader and
waits for it to come back:

```sh
PS4_HOST=<console-ip> bash scripts/ps4_deploy.sh
```

This needs the pairing page reachable on the LAN — that is, the `pin_lan` file described under Pairing.

## Credits

- A **PS4 port of [ProsperoSunshine](https://github.com/Darkatek7/ProsperoSunshine)** by
  [Darkatek7](https://github.com/Darkatek7). All the PS5 host work, and the Sunshine port it stands on, are theirs.
- Built on [Sunshine](https://github.com/LizardByte/Sunshine) and
  [moonlight-common-c](https://github.com/moonlight-stream/moonlight-common-c).
- PS4 screen capture uses **PBS (PlayStation Broadcast System)** by
  [seregonwar](https://github.com/seregonwar). The injection borrows a ptrace technique from prospero-menu / libNineS
  (John Tornblom).

## License

GPL-3.0-only, like Sunshine and ProsperoSunshine, which this builds on (`LICENSE`). Third-party components and their
licences are listed in `docs/licenses.md`.
