// SPDX-License-Identifier: GPL-3.0-only
// pbs_session.h. Built with PBS's own stream defines (cmake/ps4.cmake), against its sources in .cache/deps/src.
#include "platform/ps4/pbs_session.h"
#include "platform/ps4/capture/capture.h"
#include "platform/ps4/capture/request.h"
#include "platform/ps4/system/firmware.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <ps4/kernel.h>

#define PS_PBS_HEIGHT 720
#define PS_PBS_READ_LIMIT 0x200000  // PBS reads into 2 MiB
#define PS_PBS_AVCAP_BUSY 0x80a70008u
#define PS_PBS_RING_OVERRUN 0x80a70004u
// On a Moonlight reconnect the SceRemotePlay daemon PBS injects into is torn down and respawned; the whole open is retried
// (with a fresh pbs_ps4_capture_reset each time) until it succeeds or this many ms elapse, to ride out that respawn window.
// Kept short enough not to outlast the client's own stream-start timeout; a single failed attempt still leaves the process
// unquarantined, so the client's next reconnect also starts clean.
#define PS_PBS_OPEN_DEADLINE_MS 6000u
// A launch/display change can briefly starve the encoder. Give empty reads
// time to recover, but do not retry a hard native error or an uncertain RPC.
#define PS_PBS_PAUSE_MS 1000u
#define PS_PBS_STALL_MS 8000u

// PBS retains this FILE pointer until capture_end, including across warm reconnects.
static FILE *session_log;
static int stream_active;
static void *handle;
static void *audio_handle;
static int began, initialized, started;
static uint64_t last_frame_ms;
static int capture_paused;
static const char *read_failure = "";
static int read_failure_code;
static int audio_failed;
static int last_release_failed;
static uint64_t packets;
static uint64_t discontinuities;
static uint64_t next_overrun_log_ms;
static unsigned configured_bitrate_kbps;
static int reused_capture;
static uint64_t stats_since_ms, stats_bytes, stats_frames, stats_idrs;
// Warm capture: once opened, the SceRemotePlay daemon PBS injects into is held across Moonlight streams instead of torn
// down, because releasing it is what makes the daemon respawn (and a respawned-then-reused instance is the only one that
// re-opens cleanly). A reconnect then reuses the live capture — re-sending the cached SPS/PPS and asking for a keyframe —
// so there is no teardown/respawn race. warm is set once the daemon is streaming; capture_lost is set when a read fails
// mid-stream (the daemon died under us), which forces the next open to tear down and cold-open instead of reusing.
static int warm;
static int capture_lost;
static uint8_t warm_headers[8 + 128 + 128];  // maximum Annex B SPS + PPS
static size_t warm_headers_len;

static uint64_t milliseconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void note(const char *format, const char *what, int value) {
    if (!session_log) return;
    fprintf(session_log, format, what, value);
    fflush(session_log);
}

// A teardown/reconnect breadcrumb, flushed to the session log before the step it names runs, so if that step brings the
// host down the log's last line points at it. Used to localise an intermittent crash seen during rapid reconnect.
static void mark(const char *what) {
    if (!session_log) return;
    fprintf(session_log, ">> %s\n", what);
    fflush(session_log);
}

// Releases whatever an open set up (Stop, Close, Term, capture end), leaving the session log open so a retry can keep
// writing to it. Returns 0, or negative if a release step failed.
static int release_session(void) {
    int failed = last_release_failed;
    if (ps_pbs_audio_close() < 0) failed = -1;  // release audio before video
    audio_failed = 0;
    if (started) {
        mark("release: Stop");
        const int rc = pbs_ps4_stop(handle);
        note("%s -> %08x\n", "Stop", rc);
        if (rc < 0) failed = -1;
        started = 0;
    }
    if (handle) {
        mark("release: Close");
        const int rc = pbs_ps4_close(handle);
        note("%s -> %08x\n", "Close", rc);
        if (rc < 0) failed = -1;
        handle = NULL;
    }
    if (initialized) {
        mark("release: Term");
        const int rc = pbs_ps4_term();
        note("%s -> %08x\n", "Term", rc);
        if (rc < 0) failed = -1;
        initialized = 0;
    }
    if (began) {
        mark("release: capture_end");
        pbs_ps4_capture_end();
        if (pbs_ps4_capture_cleanup_pending()) {
            mark("release: native cleanup remains uncertain");
            failed = -1;
        }
        began = 0;
    }
    configured_bitrate_kbps = 0;
    last_release_failed = failed;
    mark(failed ? "release: incomplete" : "release: done");
    return failed;
}

// Ends a Moonlight stream. The capture daemon is kept warm (Init/Open/Start held) so the next stream reuses it without a
// teardown/respawn, unless the capture was lost mid-stream. The daemon, audio channel and its report FILE stay alive
// together; ps_pbs_shutdown does the real daemon release on host exit.
int ps_pbs_close(void) {
    if (!stream_active) return 0;
    stream_active = 0;
    mark("close: begin");
    if (warm && started && handle && !capture_lost) {
        // Keep BOTH the video daemon and the audio channel warm: inject nothing into SceRemotePlay during a reconnect
        // teardown. The injected audio Stop/Close here was faulting the host (SIGBUS / general protection fault in the
        // ptrace call path) when a reconnect tore down while the client still held its session open (the Moonlight
        // Resume/Quit menu). Holding the audio channel open across reconnects removes that inject from the hot teardown
        // path entirely; the channel is only Stopped/Closed on the cold/lost path and on host shutdown.
        mark("close: holding daemon + audio warm");
        if (session_log) {
            fprintf(session_log, "stream end: packets=%llu, capture + audio held warm for reconnect\n",
                    (unsigned long long)packets);
            // The active PBS worker still holds this same FILE* for its report.
            // Closing it here was a use-after-close on a subsequent warm reconnect.
            fflush(session_log);
        }
        return 0;
    }
    // Not warm, or the capture died under us: release the daemon fully (audio + video) so the next open cold-opens fresh.
    // This is the only close path that injects Stop/Close, and it does not run on an ordinary reconnect.
    mark("close: releasing daemon");
    const int failed = release_session();
    warm = 0;
    capture_lost = 0;
    if (session_log) {
        fprintf(session_log, "session end: packets=%llu released=%s\n", (unsigned long long)packets,
                failed ? "WITH ERRORS (see release details)" : "ok");
        fclose(session_log);
        session_log = NULL;
    }
    return failed;
}

// Full daemon release, called once on host shutdown (main_ps4.cpp) so the held warm capture is handed back to the system
// (native Remote Play can run again, and the next host load starts clean). Safe to call with nothing open.
int ps_pbs_shutdown(void) {
    if (!began && !started && !handle && !initialized && !audio_handle && !warm && !session_log && !stream_active)
        return last_release_failed;
    stream_active = 0;
    const int failed = release_session();  // Stop/Close/Term/capture end before closing its retained report
    warm = 0;
    capture_lost = 0;
    if (session_log) {
        fprintf(session_log, "host shutdown: native capture release %s\n", failed ? "INCOMPLETE" : "ok");
        fclose(session_log);
        session_log = NULL;
    }
    return failed;
}

// One open attempt: begin -> Init -> request -> OpenVideoEx -> wait SPS/PPS -> Start. Returns the header length (>0) or a
// negative step code (logged): -3 begin refused, -4 Init, -5 request, -6 OpenVideoEx, -7 no SPS/PPS, -8 Start. Leaves
// began/initialized/handle/started set as far as it reached; the caller releases them with release_session().
static int open_sequence(unsigned bitrate_kbps, uint8_t *headers, size_t capacity) {
    FILE *pbs_log = session_log ? session_log : stderr;
    if (pbs_ps4_capture_begin(pbs_log)) {
        note("%s\n", "capture begin refused: unresolved previous ownership/teardown", 0);
        return -3;
    }
    began = 1;
    // Right after a previous host process let the capture go, its SceRemotePlay worker and gates can still be winding
    // down, and the first Init collides (seen once as Init -> error, which then poisoned that whole host load). PBS's
    // remote Init rolls its own control/attach back on failure, so a bounded retry is safe and mirrors PBS's own
    // transient-busy retry on OpenVideoEx. Give it up to ~2 s before giving up for good.
    int rc = -1;
    for (unsigned attempt = 1; attempt <= 5; ++attempt) {
        rc = pbs_ps4_init();
        note("%s -> %08x\n", attempt == 1 ? "Init" : "Init (retry)", rc);
        if (rc >= 0) break;
        if (attempt < 5) usleep(150000);
    }
    if (rc < 0) return -4;
    initialized = 1;
    uint32_t params[PBS_PS4_VIDEO_REQUEST_WORDS];
    if (pbs_ps4_make_video_request_at_bitrate(params, PS_PBS_HEIGHT, 0, 0, bitrate_kbps)) {
        note("%s\n", "video request rejected by PBS's ABI guard", 0);
        return -5;
    }
    // As native RemotePlay and PBS: retry only Avcap's "temporarily unavailable" with no handle returned, within ~2 s.
    // Any other failure, or a returned handle, is not retried: a blind reopen could create a second owner.
    const uint64_t open_began = milliseconds();
    unsigned busy = 0;
    for (;;) {
        rc = pbs_ps4_open(&handle, params);
        if ((uint32_t)rc != PS_PBS_AVCAP_BUSY || handle || milliseconds() - open_began >= 2016u) break;
        ++busy;
        usleep(16000);
    }
    if (busy) note("%s %d times\n", "OpenVideoEx busy, retried", (int)busy);
    note("%s -> %08x\n", "OpenVideoEx", rc);
    if (rc < 0 || !handle) {
        handle = NULL;  // a failed Open is quarantined, never closed or reopened blindly (PBS main.c)
        return -6;
    }
    // Before Start, wait for the encoder's headers as native RemotePlay does.
    unsigned char sps[128], pps[128];
    int sps_len = 0, pps_len = 0;
    const uint64_t until = milliseconds() + 2000;
    do {
        if (sps_len <= 0) sps_len = pbs_ps4_info(handle, 1, sps, sizeof sps);
        if (pps_len <= 0) pps_len = pbs_ps4_info(handle, 2, pps, sizeof pps);
        if (sps_len > 0 && pps_len > 0) break;
        usleep(5000);
    } while (milliseconds() < until);
    if (session_log) fprintf(session_log, "Pre-Start GetInfo SPS=%d PPS=%d\n", sps_len, pps_len);
    const size_t needed = 8 + (size_t)(sps_len > 0 ? sps_len : 0) + (size_t)(pps_len > 0 ? pps_len : 0);
    if (sps_len <= 0 || sps_len > 128 || pps_len <= 0 || pps_len > 128 || (sps[0] & 31) != 7 || (pps[0] & 31) != 8 ||
        needed > capacity)
        return -7;
    static const uint8_t start_code[4] = {0, 0, 0, 1};
    memcpy(headers, start_code, 4);
    memcpy(headers + 4, sps, (size_t)sps_len);
    memcpy(headers + 4 + sps_len, start_code, 4);
    memcpy(headers + 8 + sps_len, pps, (size_t)pps_len);
    rc = pbs_ps4_start(handle);
    note("%s -> %08x\n", "Start", rc);
    if (rc < 0) return -8;
    started = 1;
    last_frame_ms = milliseconds();
    return (int)needed;
}

int ps_pbs_open(const char *log_path, unsigned bitrate_kbps, uint8_t *headers, size_t capacity) {
    if (stream_active) return -1;  // a stream is already being set up (streams are serialised by the caller)
    stream_active = 1;
    // Keep the same file open while a warm daemon holds it. Rotate only when
    // opening a new report, never while a live PBS reader might still use it.
    if (!session_log) {
        struct stat st;
        session_log = fopen(log_path, stat(log_path, &st) == 0 && st.st_size > 1024 * 1024 ? "w" : "a");
    }
    packets = discontinuities = 0;
    next_overrun_log_ms = 0;
    capture_paused = 0;
    read_failure = "";
    read_failure_code = 0;
    reused_capture = 0;
    stats_since_ms = stats_bytes = stats_frames = stats_idrs = 0;
    const uint32_t firmware_version = kernel_get_fw_version();
    if (bitrate_kbps < 1000) bitrate_kbps = 1000;
    if (bitrate_kbps > 15000) bitrate_kbps = 15000;
    if (session_log) {
        char when[32] = "";
        const time_t now = time(NULL);
        struct tm local;
        if (localtime_r(&now, &local)) strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &local);
        fprintf(session_log, "\n=== %s ProsperoSunshine PBS session pid=%d fw=%08x %dp60 bitrate=%u kbps\n", when, (int)getpid(),
                firmware_version, PS_PBS_HEIGHT, bitrate_kbps);
        fflush(session_log);
    }
    // Warm reuse: a daemon from an earlier stream in this process is still held. Reconnect to it instead of reopening (which
    // would tear it down and gamble on a clean respawn). A keyframe request doubles as a liveness probe — if the worker no
    // longer answers, the daemon died while warm, so fall through to a cold open. Otherwise hand back the cached SPS/PPS and
    // ask for an IDR so the (re)connecting client has an entry point.
    if (warm && started && handle && !capture_lost && warm_headers_len > 0) {
        mark("open: warm reuse, keyframe probe");
        if (warm_headers_len <= capacity && ps_pbs_keyframe() >= 0) {
            mark("open: warm reuse ok");
            reused_capture = 1;
            memcpy(headers, warm_headers, warm_headers_len);
            if (session_log) {
                fprintf(session_log, "reusing warm capture (daemon held); %zu header bytes, keyframe requested\n",
                        warm_headers_len);
                fprintf(session_log, "encoder configured=%u kbps, new request=%u kbps%s\n",
                        configured_bitrate_kbps, bitrate_kbps,
                        configured_bitrate_kbps != bitrate_kbps ? " (unchanged until cold start)" : "");
                fflush(session_log);
            }
            last_frame_ms = milliseconds();
            return (int)warm_headers_len;
        }
        note("%s\n", "warm capture no longer responding; releasing and cold-opening", 0);
    }
    // Cold open. Drop any stale daemon state (a dead warm capture, or a half-open from a previous failure) first.
    if (began || started || handle || initialized) release_session();
    warm = 0;
    capture_lost = 0;
    // PBS finds its kernel layout at run time; without one it makes no kernel patches and no capture.
    if (!pbs_ps4_firmware_find(firmware_version)) {
        note("%s (fw=%08x)\n", "PS4 kernel layout unavailable or unsupported", (int)firmware_version);
        ps_pbs_close();
        return -2;
    }
    // Reconnect recovery for the cold path: SceRemotePlay may have been torn down and respawned since this process last
    // held it, leaving PBS quarantined with a control context pointing at a dead pid. pbs_ps4_capture_reset clears that
    // sticky state only after clean teardown or a verified new daemon (a no-op on a clean first
    // open); the whole open is retried across the respawn window. Warm reuse above means this cold path now runs only for
    // the first stream of a process or after a lost capture, not on an ordinary reconnect.
    const uint64_t open_deadline = milliseconds() + PS_PBS_OPEN_DEADLINE_MS;
    int rc;
    for (unsigned attempt = 1;; ++attempt) {
        // A failed teardown must not be hidden by wiping native ownership
        // flags. PBS now checks for a clean release or a proven new daemon.
        if (pbs_ps4_capture_reset(session_log ? session_log : stderr) < 0) {
            last_release_failed = -1;
            rc = -9;
            if (milliseconds() >= open_deadline) break;
            usleep(500000);
            continue;  // observe again; no Init/Open/attach while refused
        }
        last_release_failed = 0;
        rc = open_sequence(bitrate_kbps, headers, capacity);
        if (rc > 0) {
            configured_bitrate_kbps = bitrate_kbps;
            // Cache the parameter sets and hold this daemon warm for the next stream.
            if ((size_t)rc <= sizeof warm_headers) {
                memcpy(warm_headers, headers, (size_t)rc);
                warm_headers_len = (size_t)rc;
                warm = 1;
            }
            return rc;
        }
        release_session();  // tear down this attempt; keep the session log open for the retry
        if (milliseconds() >= open_deadline) break;
        if (session_log) {
            fprintf(session_log, "open attempt %u failed (step %d); resetting and retrying\n", attempt, rc);
            fflush(session_log);
        }
        usleep(500000);  // let SceRemotePlay finish respawning before the next attempt
    }
    ps_pbs_close();
    return rc;
}

unsigned ps_pbs_configured_bitrate(void) {
    return configured_bitrate_kbps;
}

int ps_pbs_reused_capture(void) {
    return reused_capture;
}

uint64_t ps_pbs_discontinuities(void) {
    return discontinuities;
}

int ps_pbs_capture_paused(void) { return capture_paused; }
const char *ps_pbs_read_failure(void) { return read_failure; }
int ps_pbs_read_failure_code(void) { return read_failure_code; }

// Save the reason across close(), since CaptureSession closes before reporting
// the failure to Sunshine. Never attempt to reuse a failed native capture.
static int fail_read(const char *reason, int rc) {
    read_failure = reason;
    read_failure_code = rc;
    note("%s rc=%08x\n", reason, rc);
    capture_lost = 1;
    return -1;
}

int ps_pbs_read(void *destination, size_t capacity) {
    if (!started) return fail_read("ReadVideo without started capture", -1);
    // The pinned PBS exported reader still supplies native Avcap with its own
    // metadata scratch buffer when info is NULL. We do not consume that opaque
    // metadata, so skip copying it back from SceRemotePlay on every frame.
    // flags=1: the nonblocking ring read PBS uses; the native wait can't be cancelled.
    const size_t read_capacity = capacity < PS_PBS_READ_LIMIT ? capacity : PS_PBS_READ_LIMIT;
    const int rc = pbs_ps4_read(handle, destination, read_capacity, NULL, 1);
    if ((uint32_t)rc == PS_PBS_RING_OVERRUN) {
        // The reader resynchronized; notify the live queue so it discards
        // dependent frames until an IDR, even if read() hides this event.
        ++discontinuities;
        const uint64_t now = milliseconds();
        if (now >= next_overrun_log_ms) {
            note("%s at packet %d\n", "Avcap ring overrun", (int)packets);
            next_overrun_log_ms = now + 1000;
        }
        // Let the sender coalesce the IDR request. Repeated overruns must
        // also obey the no-progress watchdog below.
    } else if (rc < 0) {
        return fail_read("ReadVideo failed", rc);
    } else if ((size_t)rc > read_capacity) {
        return fail_read("ReadVideo returned oversized frame", rc);
    } else if (rc > 0) {
        const uint64_t now = milliseconds();
        const uint64_t gap = now - last_frame_ms;
        if (capture_paused || gap >= PS_PBS_PAUSE_MS) {
            // Treat any resumed frame as potentially dependent on lost data.
            // The live queue waits for an IDR, rather than sending broken deltas.
            ++discontinuities;
            if (session_log) {
                fprintf(session_log, "ReadVideo resumed after %llu ms; waiting for fresh IDR\n",
                        (unsigned long long)gap);
                fflush(session_log);
            }
        }
        capture_paused = 0;
        if (session_log && (packets == 0 || packets == 59)) {
            fprintf(session_log, "packet[%llu] len=%d prefix=", (unsigned long long)packets, rc);
            for (int i = 0; i < 16 && i < rc; ++i) fprintf(session_log, "%02x", ((const uint8_t *)destination)[i]);
            fputc('\n', session_log);
            fflush(session_log);
        }
        ++packets;
        last_frame_ms = now;
        // Measure actual H.264 output independently of the advertised bitrate.
        // This is encoder data before FEC, RTP and audio overhead.
        if (!stats_since_ms) stats_since_ms = last_frame_ms;
        stats_bytes += (uint64_t)rc;
        ++stats_frames;
        const uint64_t elapsed = last_frame_ms - stats_since_ms;
        if (elapsed >= 5000) {
            if (session_log) {
                fprintf(session_log, "capture stats: %llu frames in %llu ms, H264=%llu kbps, keyframe requests=%llu, configured=%u kbps\n",
                        (unsigned long long)stats_frames, (unsigned long long)elapsed,
                        (unsigned long long)(stats_bytes * 8 / elapsed),
                        (unsigned long long)stats_idrs, configured_bitrate_kbps);
                fflush(session_log);
            }
            stats_since_ms = last_frame_ms;
            stats_bytes = stats_frames = stats_idrs = 0;
        }
        return rc;
    }
    const uint64_t gap = milliseconds() - last_frame_ms;
    if (gap >= PS_PBS_STALL_MS)
        return fail_read("ReadVideo stalled for 8 s", (int)gap);
    if (!capture_paused && gap >= PS_PBS_PAUSE_MS) {
        capture_paused = 1;
        note("%s after %d packets\n", "ReadVideo paused; allowing display transition", (int)packets);
    }
    return 0;
}

int ps_pbs_keyframe(void) {
    if (!started) return -1;
    ++stats_idrs;
    const int rc = pbs_ps4_keyframe(handle);
    if (rc < 0) note("%s -> %08x\n", "Keyframe", rc);
    return rc < 0 ? -1 : 0;
}

int ps_pbs_audio_open(void) {
    if (!started || audio_failed) return -1;
    if (audio_handle) {
        // Audio is held warm across reconnects (see ps_pbs_close): the channel from the previous stream is still open on
        // the held daemon, so reuse it without re-injecting OpenAudioEx/Start. The caller's audio bridge is still per-stream.
        note("%s\n", "audio reuse (held warm on daemon)", 0);
        return 0;
    }
    // 16-byte OpenAudioEx config, taken verbatim from a live Remote Play session (ps4debug on SceRemotePlay pid 47: found
    // remoteplay's call site OpenAudioEx(&handle, &obj+0x204) and read the exact bytes it passes — three live buffers all
    // agreed). RemotePlay uses OpenAudioEx, NOT the plain OpenAudio, and this is the config the AV service accepts:
    //   [0x00]=0  [0x04]=0  [0x08]=1  [0x0C]=0x1f400 (128000)
    // +0x04 is 0 here, so the libSceAvcap config[+4]==2 branch (which needs extra caller setup we don't have — the source
    // of our earlier 0x80a90005) is skipped; this is the normal full game-audio session. pbs_ps4_audio_open resolves
    // sceVshAvcapOpenAudioEx and Starts the returned handle, as RemotePlay does.
    static const uint8_t config[16] = {
        0x00, 0x00, 0x00, 0x00,  // [0x00] = 0
        0x00, 0x00, 0x00, 0x00,  // [0x04] = 0
        0x01, 0x00, 0x00, 0x00,  // [0x08] = 1
        0x00, 0xf4, 0x01, 0x00,  // [0x0C] = 128000 (0x1f400)
    };
    const int rc = pbs_ps4_audio_open(&audio_handle, config, sizeof config);
    note("%s -> %08x\n", "audio open", rc);  // PBS logs the handle and the OpenAudioEx/Start return codes
    if (rc < 0 || !audio_handle) {
        audio_failed = 1;
        return rc < 0 ? rc : -1;
    }
    return 0;
}

int ps_pbs_audio_read(void *destination, size_t capacity) {
    if (!audio_handle || audio_failed) return -1;
    // Audio uses the same exported reader; it also needs no returned metadata.
    const int rc = pbs_ps4_audio_read(audio_handle, destination, capacity, NULL);
    if (rc < 0 || (size_t)rc > capacity || (rc % (2 * sizeof(float))) != 0) {
        // A failed call may have left the shared RPC context uncertain. Do
        // not hammer the worker or re-open audio on a warm reconnect. Leave
        // teardown to the existing serialized release path.
        audio_failed = 1;
        note("%s rc=%08x\n", "ReadAudio failed or malformed; muted until cold start", rc);
        return rc < 0 ? rc : -1;
    }
    return rc;
}

int ps_pbs_audio_close(void) {
    if (!audio_handle) return 0;
    mark("audio_close: Stop/Close");
    const int rc = pbs_ps4_audio_close(audio_handle);
    note("%s -> %08x\n", "audio close", rc);
    audio_handle = NULL;
    if (rc < 0) {
        last_release_failed = -1;
        mark("audio_close: failed");
    }
    return rc < 0 ? -1 : 0;
}

