// SPDX-License-Identifier: GPL-3.0-only
// Exercise the real session wrapper with a fake PBS that retains its report
// FILE pointer exactly as the capture and remote implementations do.
#include "platform/ps4/pbs_session.h"
#include "platform/ps4/capture/capture.h"
#include "platform/ps4/capture/request.h"
#include "platform/ps4/system/firmware.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static FILE *report;
static int report_fd = -1;
static int video_handle, audio_handle;
static int begins, ends, keyframes, overrun, frame_ready, audio_ready;
static int video_error, audio_error, oversized, audio_reads, long_headers;
static int reset_refused, cleanup_pending, audio_close_error;
// Linker wraps only calls made by the code under test; no real waits.
static uint64_t fake_ms = 10000;
int __wrap_clock_gettime(clockid_t clock, struct timespec *ts) {
    assert(clock == CLOCK_MONOTONIC);
    ts->tv_sec = fake_ms / 1000;
    ts->tv_nsec = (fake_ms % 1000) * 1000000;
    return 0;
}

static void report_write(void) {
    assert(report);
    assert(fcntl(report_fd, F_GETFD) != -1);
    assert(fputs("fake PBS report\n", report) >= 0);
    assert(fflush(report) == 0);
}

uint32_t kernel_get_fw_version(void) { return 0x14020001u; }
const pbs_ps4_firmware *pbs_ps4_firmware_find(uint32_t version) {
    static const pbs_ps4_firmware fw = {0};
    return version == kernel_get_fw_version() ? &fw : NULL;
}
int pbs_ps4_make_video_request_at_bitrate(uint32_t *out, unsigned height,
                                          unsigned usage, unsigned paste, unsigned bitrate) {
    assert(height == 720 && !usage && !paste && bitrate >= 1000 && bitrate <= 15000);
    memset(out, 0, PBS_PS4_VIDEO_REQUEST_WORDS * sizeof(*out));
    return 0;
}
int pbs_ps4_capture_reset(FILE *log) {
    assert(log);
    if (reset_refused) {
        fake_ms += 6000; // simulate timeout without sleeping in this regression
        return -1;
    }
    return 0;
}
int pbs_ps4_capture_cleanup_pending(void) { return cleanup_pending; }
int pbs_ps4_capture_begin(FILE *log) {
    ++begins;
    report = log;
    report_fd = fileno(log);
    report_write();
    return 0;
}
void pbs_ps4_capture_end(void) {
    report_write();
    ++ends;
    report = NULL;
}
int pbs_ps4_init(void) { return 0; }
int pbs_ps4_term(void) { return 0; }
int pbs_ps4_open(void **handle, const void *params) {
    assert(params);
    *handle = &video_handle;
    return 0;
}
int pbs_ps4_start(void *handle) { assert(handle == &video_handle); return 0; }
int pbs_ps4_stop(void *handle) { assert(handle == &video_handle); report_write(); return 0; }
int pbs_ps4_close(void *handle) { assert(handle == &video_handle); report_write(); return 0; }
int pbs_ps4_info(void *handle, unsigned type, void *out, size_t size) {
    assert(handle == &video_handle && size && (type == 1 || type == 2));
    memset(out, 0, size);
    ((unsigned char *)out)[0] = type == 1 ? 0x67 : 0x68;
    return long_headers ? 128 : 1;
}
int pbs_ps4_read(void *handle, void *out, size_t size, void *info, int flags) {
    assert(handle == &video_handle && out && size && !info && flags == 1);
    if (video_error) return video_error;
    if (oversized) return (int)size + 1;
    if (overrun) {
        overrun = 0;
        return (int)0x80a70004u;
    }
    if (frame_ready) {
        frame_ready = 0;
        assert(size >= 8);
        memset(out, 0x65, 8);
        return 8;
    }
    return 0;
}
int pbs_ps4_keyframe(void *handle) {
    assert(handle == &video_handle);
    report_write();
    ++keyframes;
    return 0;
}
int pbs_ps4_audio_open(void **handle, const void *config, size_t size) {
    assert(config && size == 16);
    *handle = &audio_handle;
    return 0;
}
int pbs_ps4_audio_read(void *handle, void *out, size_t size, void *info) {
    assert(handle == &audio_handle && out && size && !info);
    ++audio_reads;
    if (audio_error) return audio_error;
    if (audio_ready) {
        audio_ready = 0;
        assert(size >= 8);
        memset(out, 0, 8);
        return 8;
    }
    return 0;
}
int pbs_ps4_audio_close(void *handle) {
    assert(handle == &audio_handle);
    report_write();
    return audio_close_error;
}

int main(void) {
    char path[] = "/tmp/ps4-pbs-session-XXXXXX";
    const int tmp = mkstemp(path);
    assert(tmp >= 0 && close(tmp) == 0);
    uint8_t headers[512], frame[32];
    assert(ps_pbs_open(path, 1000, headers, sizeof headers) == 10);
    assert(ps_pbs_configured_bitrate() == 1000 && !ps_pbs_reused_capture());
    assert(ps_pbs_audio_open() == 0);
    frame_ready = audio_ready = 1;
    assert(ps_pbs_read(frame, sizeof frame) == 8 && frame[0] == 0x65);
    assert(ps_pbs_audio_read(frame, sizeof frame) == 8 && frame[0] == 0);
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == -1);
    const int held_fd = report_fd;
    overrun = 1;
    assert(ps_pbs_read(frame, sizeof frame) == 0);
    // Overrun requests are coalesced by the live queue, not in the read loop.
    assert(ps_pbs_discontinuities() == 1 && keyframes == 0);
    assert(ps_pbs_keyframe() == 0 && keyframes == 1);

    // Disconnecting must not close the retained report or daemon.
    assert(ps_pbs_close() == 0);
    assert(ps_pbs_close() == 0);
    assert(ends == 0 && fcntl(held_fd, F_GETFD) != -1);
    report_write();
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 10);
    assert(ps_pbs_reused_capture() && ps_pbs_configured_bitrate() == 1000);
    assert(ps_pbs_discontinuities() == 0 && begins == 1);
    assert(report_fd == held_fd && ps_pbs_audio_open() == 0);
    assert(ps_pbs_close() == 0);
    ps_pbs_shutdown();
    assert(ends == 1 && ps_pbs_configured_bitrate() == 0);
    assert(fcntl(held_fd, F_GETFD) == -1 && errno == EBADF);
    ps_pbs_shutdown();

    // A cold start can finally apply the changed bitrate.
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 10);
    assert(begins == 2 && ps_pbs_configured_bitrate() == 3000 && !ps_pbs_reused_capture());
    assert(ps_pbs_close() == 0);
    ps_pbs_shutdown();
    assert(ends == 2);

    // Largest legal parameter sets are cached, too.
    long_headers = 1;
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 264);
    assert(ps_pbs_close() == 0);
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 264);
    assert(ps_pbs_reused_capture());
    long_headers = 0;

    // A temporary launch/display pause survives the old 3-second cutoff.
    fake_ms += 1000;
    assert(ps_pbs_read(frame, sizeof frame) == 0 && ps_pbs_capture_paused());
    fake_ms += 3000;
    assert(ps_pbs_read(frame, sizeof frame) == 0 && ps_pbs_capture_paused());
    frame_ready = 1;
    assert(ps_pbs_read(frame, sizeof frame) == 8 && !ps_pbs_capture_paused());
    assert(ps_pbs_discontinuities() == 1);
    // A positive read can also reveal a long gap even without empty reads.
    fake_ms += 1100;
    frame_ready = 1;
    assert(ps_pbs_read(frame, sizeof frame) == 8 && ps_pbs_discontinuities() == 2);

    // An audio read failure is latched until a cold start, while video
    // can keep flowing. Even warm reuse won't send another native RPC.
    assert(ps_pbs_audio_open() == 0);
    audio_error = -123;
    assert(ps_pbs_audio_read(frame, sizeof frame) == -123);
    const int after_error = audio_reads;
    assert(ps_pbs_audio_read(frame, sizeof frame) < 0 && audio_reads == after_error);
    frame_ready = 1;
    assert(ps_pbs_read(frame, sizeof frame) == 8);
    assert(ps_pbs_close() == 0 && ps_pbs_open(path, 3000, headers, sizeof headers) == 264);
    assert(ps_pbs_audio_open() < 0 && audio_reads == after_error);
    audio_error = 0;

    // A genuine native fault still ends the stream immediately. Preserve the
    // original error even after the wrapper closes the session.
    video_error = (int)0x80a70042u;
    assert(ps_pbs_read(frame, sizeof frame) < 0);
    assert(ps_pbs_read_failure_code() == video_error);
    assert(ps_pbs_close() == 0);
    assert(strcmp(ps_pbs_read_failure(), "ReadVideo failed") == 0);
    video_error = 0;
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 10);
    assert(!ps_pbs_reused_capture() && ps_pbs_audio_open() == 0);
    // A stream that never progresses must still end, even with overruns.
    fake_ms += 8000;
    overrun = 1;
    assert(ps_pbs_read(frame, sizeof frame) < 0);
    assert(strcmp(ps_pbs_read_failure(), "ReadVideo stalled for 8 s") == 0);
    assert(ps_pbs_close() == 0);
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 10);
    oversized = 1;
    assert(ps_pbs_read(frame, sizeof frame) < 0);
    assert(strcmp(ps_pbs_read_failure(), "ReadVideo returned oversized frame") == 0);
    assert(ps_pbs_close() == 0);
    assert(ps_pbs_shutdown() == 0);

    // A cleanup error must be visible to the shutdown caller, including
    // errors previously ignored by the wrapper's void audio close.
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 10);
    assert(ps_pbs_audio_open() == 0);
    audio_close_error = -7;
    cleanup_pending = 1;
    assert(ps_pbs_shutdown() < 0);
    assert(ps_pbs_shutdown() < 0);  // preserve the failed release result
    audio_close_error = 0;
    const int prior_begins = begins;
    reset_refused = 1;
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == -9);
    assert(begins == prior_begins);  // never call Init/Open on refusal
    assert(ps_pbs_shutdown() < 0);
    // A checked reset may succeed if a new native daemon is confirmed.
    reset_refused = cleanup_pending = 0;
    assert(ps_pbs_open(path, 3000, headers, sizeof headers) == 10);
    assert(ps_pbs_shutdown() == 0);
    assert(unlink(path) == 0);
    puts("ps4_pbs_session_test: OK");
}

