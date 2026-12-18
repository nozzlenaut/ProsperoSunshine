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
#include <unistd.h>

static FILE *report;
static int report_fd = -1;
static int video_handle, audio_handle;
static int begins, ends, keyframes, overrun, frame_ready, audio_ready;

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
void pbs_ps4_capture_reset(FILE *log) { assert(log); }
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
    ((unsigned char *)out)[0] = type == 1 ? 0x67 : 0x68;
    return 1;
}
int pbs_ps4_read(void *handle, void *out, size_t size, void *info, int flags) {
    assert(handle == &video_handle && out && size && !info && flags == 1);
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
    return 0;
}

int main(void) {
    char path[] = "/tmp/ps4-pbs-session-XXXXXX";
    const int tmp = mkstemp(path);
    assert(tmp >= 0 && close(tmp) == 0);
    uint8_t headers[256], frame[32];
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
    assert(ps_pbs_discontinuities() == 1 && keyframes == 1);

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
    assert(unlink(path) == 0);
    puts("ps4_pbs_session_test: OK");
}

