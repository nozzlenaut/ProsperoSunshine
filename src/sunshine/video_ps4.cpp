// SPDX-License-Identifier: GPL-3.0-only
// Replaces Sunshine's video.cpp on the PS4. Like the PS5 host there is no encoder in the host: a capture backend delivers
// H.264 and its frames go straight into the stream's packet queue. The backend is the console's screen through PBS-Payload
// (platform/ps4/pbs_backend.hpp), 720p60; ps4_capture = replay in sunshine.conf replays a recorded file instead
// (capture/replay_backend.hpp). One stream at a time, H.264 and SDR only.
#include "capture/capture_session.hpp"
#include "capture/replay_backend.hpp"
#include "platform/ps4/pbs_backend.hpp"
#include "platform/ps4/audio_bridge.hpp"
#include "platform/ps4/pbs_session.h"
#include "video/ps4_live_queue.hpp"
#include "video/ps4_frame_stats.hpp"
#include "src/config.h"
#include "src/file_handler.h"
#include "src/globals.h"
#include "src/input.h"
#include "src/logging.h"
#include "src/platform/common.h"
#include "src/stream.h"
#include "src/video.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using namespace std::literals;

namespace video {
// 1 is "disabled" for HEVC and AV1 in Sunshine: only H.264 is offered.
int active_hevc_mode = 1;
int active_av1_mode = 1;
bool last_encoder_probe_supported_ref_frames_invalidation = false;
std::array<bool, 3> last_encoder_probe_supported_yuv444_for_codec = {false, false, false};
std::array<bool, 3> last_encoder_probe_supported_dynamic_range_for_codec = {false, false, false};
std::array<bool, 3> last_encoder_probe_supported_dynamic_range_yuv444_for_codec = {false, false, false};

namespace {
// Where the picture comes from, from sunshine.conf. ps4_capture: pbs (the screen, default) or replay. The replay plays
// replay_file at replay_fps, else replay.h264 in the data folder at 60 fps.
struct capture_settings {
    bool replay = false;
    std::filesystem::path file;
    int fps = 60;
};

capture_settings read_capture_settings() {
    capture_settings settings{false, platf::appdata() / "replay.h264", 60};
    const auto conf = config::parse_config(file_handler::read_file(config::sunshine.config_file.c_str()));
    if (const auto it = conf.find("ps4_capture"); it != conf.end()) {
        if (it->second == "replay") settings.replay = true;
        else if (it->second != "pbs") BOOST_LOG(warning) << "ps4_capture in sunshine.conf is pbs or replay; using pbs"sv;
    }
    if (const auto it = conf.find("replay_file"); it != conf.end() && !it->second.empty()) settings.file = it->second;
    if (const auto it = conf.find("replay_fps"); it != conf.end()) {
        try {
            settings.fps = std::clamp(std::stoi(it->second), 1, 240);
        } catch (...) {
            BOOST_LOG(warning) << "replay_fps in sunshine.conf is not a number, using 60"sv;
        }
    }
    return settings;
}

// A frame for one stream's session. The session counts it until the video broadcast thread sent or dropped it, and
// stream::session::join() waits for that (patch 0026).
struct counted_packet final : packet_raw_generic {
    counted_packet(std::vector<uint8_t> &&bytes, int64_t index, bool idr, stream::session_t *session,
                   const std::shared_ptr<std::atomic<std::size_t>> &outstanding)
        : packet_raw_generic(std::move(bytes), index, idr), ref(session), outstanding(outstanding) {
        channel_data = session;
        outstanding->fetch_add(1, std::memory_order_relaxed);
    }
    ~counted_packet() override { outstanding->fetch_sub(1, std::memory_order_relaxed); }
    stream::session::video_frame_ref_t ref;
    // Shared ownership: the sender can destroy a packet after capture returns.
    std::shared_ptr<std::atomic<std::size_t>> outstanding;
};

// The one stream that captures. A new stream ends the running one and waits for it to let go.
struct {
    std::mutex mutex;
    std::condition_variable released;
    safe::mail_raw_t::event_t<bool> shutdown;  // of the running stream, empty while none runs
} current;
}

std::optional<bool> hdr_conflict(bool) { return std::nullopt; }

int probe_encoders() {
    const auto settings = read_capture_settings();
    if (!settings.replay) {
        BOOST_LOG(info) << "PS4 video: the console's screen through PBS, 720p60 H.264"sv;
        return 0;
    }
    std::error_code ec;
    if (!std::filesystem::exists(settings.file, ec))
        BOOST_LOG(warning) << "PS4 video: "sv << settings.file.string() << " does not exist yet; streams fail until it does"sv;
    BOOST_LOG(info) << "PS4 video: replaying "sv << settings.file.string() << " at "sv << settings.fps << " fps, H.264 only"sv;
    return 0;
}

// Keep the capture lease until all native/session cleanup has completed.
static void capture_impl(safe::mail_t mail, config_t config, stream::session_t *channel_data) {
    auto shutdown_event = mail->event<bool>(mail::shutdown);
    auto packets = mail::man->queue<packet_t>(mail::video_packets);
    auto idr_events = mail->event<bool>(mail::idr);
    auto touch_port_event = mail->event<input::touch_port_t>(mail::touch_port);
    auto hdr_event = mail->event<hdr_info_t>(mail::hdr);

    const auto settings = read_capture_settings();
    BOOST_LOG(info) << "PS4 capture requested "sv << config.width << 'x' << config.height << '@' << config.framerate
                    << (config.videoFormat ? ", but only H.264 is offered"sv : ""sv)
                    << (settings.replay ? ""sv : ", delivering 1280x720@60"sv);
    input::touch_port_t port{};
    port.width = port.logical_width = settings.replay ? config.width : 1280;
    port.height = port.logical_height = settings.replay ? config.height : 720;
    touch_port_event->raise(port);
    hdr_event->raise(std::make_unique<hdr_info_raw_t>(false));

    {
        std::unique_lock lock(current.mutex);
        if (current.shutdown) {
            BOOST_LOG(info) << "PS4 capture: a new stream started, ending the running one"sv;
            current.shutdown->raise(true);
            if (!current.released.wait_for(lock, 5s, [] { return !current.shutdown; })) {
                BOOST_LOG(warning) << "PS4 capture: the running stream did not end; ending the new one"sv;
                shutdown_event->raise(true);
                return;
            }
        }
        current.shutdown = shutdown_event;
    }
    const auto release = util::fail_guard([] {
        {
            std::lock_guard lock(current.mutex);
            current.shutdown.reset();
        }
        current.released.notify_all();
    });

    // config.bitrate is in kbit/s; PBS takes 1000..15000.
    const unsigned kbps = config.bitrate > 0 ? static_cast<unsigned>(std::clamp(config.bitrate, 1000, 15000)) : 10000;
    std::unique_ptr<prospero::CaptureBackend> backend;
    if (settings.replay) backend = std::make_unique<prospero::ReplayBackend>(settings.file, settings.fps);
    else backend = prospero::make_pbs_capture_backend(kbps, (platf::appdata() / "pbs_capture.log").string());
    prospero::CaptureSession session(std::move(backend));
    // The session's frame buffer is 4 MB, and a payload's heap is small: out of memory ends this stream, not the host.
    int start_rc = -1;
    try {
        start_rc = session.start();
    } catch (const std::bad_alloc &) {
        BOOST_LOG(error) << "PS4 capture: out of memory opening the capture, ending the stream"sv;
        shutdown_event->raise(true);
        return;
    }
    if (const int rc = start_rc) {
        if (settings.replay)
            BOOST_LOG(error) << "PS4 capture: "sv << settings.file.string()
                             << " can't be replayed (missing, or no SPS, PPS or IDR in it): "sv << rc;
        else
            BOOST_LOG(error) << "PS4 capture: the screen capture didn't open: "sv << prospero::pbs_open_error(rc) << " ("sv << rc
                             << "); pbs_capture.log has PBS's steps"sv;
        shutdown_event->raise(true);
        return;
    }
    if (settings.replay)
        BOOST_LOG(info) << "PS4 capture: replaying "sv << settings.file.string() << " at "sv << settings.fps << " fps"sv;
    else {
        const unsigned configured = ps_pbs_configured_bitrate();
        BOOST_LOG(info) << "PS4 capture: screen capture open, 1280x720@60, requested "sv << kbps
                        << " kbit/s, encoder configured "sv << configured << " kbit/s"sv;
        if (configured != kbps)
            BOOST_LOG(warning) << "PS4 capture: bitrate unchanged on warm reconnect; restart the host or reboot the console to apply the new bitrate"sv;
    }

    // Game audio: open the PBS audio channel and feed each ReadAudio frame into the audio bridge, all on this capture
    // thread — audio and video reads share one injection context and must not run concurrently (pbs_session.h). The mic
    // (platform_ps4.cpp) drains the bridge. Avcap delivers interleaved float32 stereo at 48 kHz in [-1,1], exactly what
    // Sunshine's Opus float encoder consumes, so the samples pass through unconverted.
    bool audio_open = false;
    const auto close_audio_bridge = util::fail_guard([&] {
        if (audio_open) prospero::audio_bridge::close();
    });
    std::error_code audio_ec;
    const bool audio_disabled = std::filesystem::exists(platf::appdata() / "no_game_audio", audio_ec);
    if (!settings.replay && audio_disabled)
        BOOST_LOG(info) << "PS4 diagnostics: native game audio disabled; streaming silence"sv;
    // Allocate floats, not byte storage reinterpreted as floats, and pass the
    // byte capacity to PBS. A malformed length must not overrun the buffer.
    std::vector<float> audio_buf;
    if (!settings.replay && !audio_disabled && ps_pbs_audio_open() == 0) {
        audio_buf.resize(64 * 1024 / sizeof(float));
        prospero::audio_bridge::open(48000u * 2u / 4u);  // ~250 ms of 48 kHz stereo float, to bound latency
        audio_open = true;
        BOOST_LOG(info) << "PS4 audio: capturing game audio (float32 stereo 48 kHz)"sv;
    }

    // Number frames from 1: Moonlight drops frame 0, so starting at 0 would waste the opening IDR and the client would
    // wait for a later keyframe before it had a picture (the same reason upstream numbers the PS5 stream from 1).
    const auto audio_capacity = audio_buf.size() * sizeof(float);
    // A failing native audio read must not be retried every loop. Silence
    // through the bridge keeps the stream usable if video remains healthy.
    const auto read_audio = [&](bool discard) {
        if (!audio_open) return;
        const int a = ps_pbs_audio_read(audio_buf.data(), audio_capacity);
        if (a < 0) {
            BOOST_LOG(warning) << "PS4 audio: capture read failed ("sv << a
                               << "); switching to silence (pbs_capture.log has native result)"sv;
            prospero::audio_bridge::close();
            audio_open = false;
            return;
        }
        if (!discard && a > 0 && static_cast<std::size_t>(a) <= audio_capacity && a % (2 * sizeof(float)) == 0)
            prospero::audio_bridge::push(audio_buf.data(), static_cast<std::size_t>(a) / sizeof(float));
    };
    const auto report_read_failure = [&] {
        if (settings.replay) return;
        if (*ps_pbs_read_failure())
            BOOST_LOG(error) << "PS4 capture: native read failure: "sv << ps_pbs_read_failure()
                             << " (code "sv << ps_pbs_read_failure_code() << "); see pbs_capture.log"sv;
    };
    int64_t next_index = 1;
    prospero::EncodedFrame frame;
    using clock = std::chrono::steady_clock;
    // Reusing the encoder can replay seconds of old video (one observed stream
    // read 1,697 frames in five seconds). Drain it without enqueueing anything.
    // Require a short empty period, rather than treating a ring overrun as
    // proof that every stale frame is gone. Do the same for old audio samples.
    if (!settings.replay && ps_pbs_reused_capture()) {
        const auto until = clock::now() + 5s;
        std::size_t discarded = 0;
        unsigned empty_reads = 0;
        while (!shutdown_event->peek() && clock::now() < until && empty_reads < 3) {
            read_audio(true);
            const auto status = session.read(frame, 0ms);
            if (status == prospero::CaptureStatus::frame) {
                ++discarded;
                empty_reads = 0;
            } else if (status == prospero::CaptureStatus::timeout) {
                ++empty_reads;
                std::this_thread::sleep_for(1ms);
            } else {
                report_read_failure();
                shutdown_event->raise(true);
                break;
            }
        }
        BOOST_LOG(info) << "PS4 capture: discarded "sv << discarded << " stale frames on warm reconnect"sv;
        if (empty_reads < 3 && !shutdown_event->peek()) {
            BOOST_LOG(warning) << "PS4 capture: could not drain warm backlog in 5 s; reconnect or restart the host"sv;
            shutdown_event->raise(true);
        }
    }

    // Bound outstanding *encoded frames*, including those held by the paced
    // sender. If the link falls behind, recover at an IDR, not arbitrary deltas.
    // In replay mode preserve the old behaviour for the recorded file.
    auto outstanding = std::make_shared<std::atomic<std::size_t>>(0);
    prospero::Ps4LiveQueue live;
    prospero::Ps4FrameTiming timing;
    std::uint64_t seen_discontinuities = settings.replay ? 0 : ps_pbs_discontinuities();
    bool requested_idr = false;
    clock::time_point next_idr_request{};
    auto next_stats = clock::now() + 5s;
    std::size_t skipped = 0, peak_pending = 0;
    while (!shutdown_event->peek()) {
        // During a display/capture pause prioritize recovery of video, not
        // extra remote audio reads. The audio bridge supplies paced silence.
        if (settings.replay || !ps_pbs_capture_paused()) read_audio(false);
        if (idr_events->peek()) {
            idr_events->pop();
            requested_idr = true;
        }
        const auto pending = outstanding->load(std::memory_order_relaxed);
        const auto now = clock::now();
        // Coalesce loss-recovery requests. A keyframe storm adds large frames
        // precisely when the link is struggling. Never lose a pending request:
        // defer it until the cooldown and, if recovering, until the queue drains.
        const bool recovery_request = !settings.replay && live.wants_idr(pending);
        const bool ready = settings.replay || !live.waiting() || recovery_request;
        if ((requested_idr || recovery_request) && ready &&
            (settings.replay || (!ps_pbs_capture_paused() && now >= next_idr_request))) {
            if (session.request_keyframe()) BOOST_LOG(warning) << "PS4 capture: keyframe request failed"sv;
            requested_idr = false;
            next_idr_request = now + 300ms;
        }
        if (!settings.replay && now >= next_stats) {
            BOOST_LOG(info) << "PS4 live queue: peak outstanding="sv << peak_pending
                            << ", skipped="sv << skipped << ", waiting for IDR="sv << live.waiting();
            BOOST_LOG(info) << "PS4 frame timing: captured="sv << timing.frames
                            << ", IDRs="sv << timing.idrs << ", largest frame="sv << timing.max_bytes
                            << " bytes, read gap avg/p95/max="sv << timing.average_us() / 1000.0
                            << '/' << timing.p95_us() / 1000.0 << '/' << timing.max_us / 1000.0
                            << " ms, short gaps (<8 ms)="sv << timing.short_gaps
                            << ", long gaps (>=33.334 ms)="sv << timing.long_gaps;
            timing.reset_window();
            peak_pending = skipped = 0;
            next_stats = now + 5s;
        }
        const auto status = session.read(frame, 100ms);
        if (!settings.replay) {
            const auto discontinuities = ps_pbs_discontinuities();
            if (discontinuities != seen_discontinuities) {
                live.discontinuity();
                seen_discontinuities = discontinuities;
                BOOST_LOG(info) << "PS4 capture: source discontinuity; waiting for fresh IDR"sv;
            }
        }
        if (status == prospero::CaptureStatus::timeout) continue;
        if (status != prospero::CaptureStatus::frame) {
            report_read_failure();
            BOOST_LOG(error) << "PS4 capture: the backend stopped ("sv << static_cast<int>(status) << "), ending the stream"sv;
            shutdown_event->raise(true);
            break;
        }
        if (!settings.replay) timing.observe(frame.read_time, frame.bytes.size(), frame.idr);
        const auto in_flight = outstanding->load(std::memory_order_relaxed);
        if (!settings.replay && !live.admit(frame.idr, in_flight)) {
            ++skipped;
            peak_pending = std::max(peak_pending, in_flight);
            continue;
        }
        auto packet = std::make_unique<counted_packet>(std::move(frame.bytes), next_index++, frame.idr, channel_data, outstanding);
        peak_pending = std::max(peak_pending, outstanding->load(std::memory_order_relaxed));
        packet->frame_timestamp = frame.read_time;
        packets->raise(std::move(packet));
        frame.bytes = {};
    }
}

// Native resources above are scoped. Allocation failures or other C++
// exceptions must end the stream, not unwind out of Sunshine's video thread.
void capture(safe::mail_t mail, config_t config, stream::session_t *channel_data) {
    try {
        capture_impl(mail, config, channel_data);
    } catch (const std::bad_alloc &) {
        BOOST_LOG(error) << "PS4 capture: out of memory; stopping stream"sv;
        mail->event<bool>(mail::shutdown)->raise(true);
    } catch (...) {
        BOOST_LOG(error) << "PS4 capture: unexpected exception; stopping stream"sv;
        mail->event<bool>(mail::shutdown)->raise(true);
    }
}
}

