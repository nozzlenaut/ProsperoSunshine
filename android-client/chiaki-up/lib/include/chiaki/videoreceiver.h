// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef CHIAKI_VIDEORECEIVER_H
#define CHIAKI_VIDEORECEIVER_H

#include "common.h"
#include "log.h"
#include "video.h"
#include "takion.h"
#include "frameprocessor.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CHIAKI_VIDEO_PROFILES_MAX 8
#define CHIAKI_VIDEO_WINDOW_SLOTS 3
#define CHIAKI_VIDEO_REORDER_MS 12

typedef struct chiaki_video_telemetry_t
{
	uint64_t frames_seen;
	uint64_t frames_dropped;
	uint64_t frames_fec_recovered;
	uint64_t units_received;
	uint64_t units_lost;
	uint64_t payload_bytes; // accepted video units including parity
	uint64_t frames_missing, frames_incomplete, frames_recovery_skipped, frames_decoder_rejected;
	uint64_t units_reordered, units_too_late, units_rejected;
	unsigned int width;
	unsigned int height;
} ChiakiVideoTelemetry;

typedef void (*ChiakiVideoTelemetryCallback)(const ChiakiVideoTelemetry *metrics, void *user);

typedef struct chiaki_video_frame_slot_t
{
	ChiakiFrameProcessor processor;
	ChiakiSeqNum16 index;
	uint8_t profile;
	bool active;
	bool committed;
} ChiakiVideoFrameSlot;

typedef struct chiaki_video_receiver_t
{
	struct chiaki_session_t *session;
	ChiakiLog *log;
	ChiakiVideoProfile profiles[CHIAKI_VIDEO_PROFILES_MAX];
	size_t profiles_count;
	int profile_cur; // < 1 if no profile selected yet, else index in profiles

	// Slots are independent so a later frame cannot overwrite a pending frame.
	ChiakiVideoFrameSlot slots[CHIAKI_VIDEO_WINDOW_SLOTS];
	int32_t next_index; // next frame to commit to the decoder, -1 until first packet
	ChiakiSeqNum16 newest_index;
	bool gap_waiting;
	uint64_t gap_since_ms;
	bool recovery_sent;
	ChiakiPacketStats *packet_stats;
	ChiakiVideoTelemetry telemetry;
	bool waiting_for_keyframe;
	uint64_t last_recovery_request_ms;
	uint64_t recovery_started_ms;
} ChiakiVideoReceiver;

CHIAKI_EXPORT void chiaki_video_receiver_init(ChiakiVideoReceiver *video_receiver, struct chiaki_session_t *session, ChiakiPacketStats *packet_stats);
CHIAKI_EXPORT void chiaki_video_receiver_fini(ChiakiVideoReceiver *video_receiver);

/**
 * Called after receiving the Stream Info Packet.
 *
 * @param video_receiver
 * @param profiles Array of profiles. Ownership of the contained header buffers will be transferred to the ChiakiVideoReceiver!
 * @param profiles_count must be <= CHIAKI_VIDEO_PROFILES_MAX
 */
CHIAKI_EXPORT void chiaki_video_receiver_stream_info(ChiakiVideoReceiver *video_receiver, ChiakiVideoProfile *profiles, size_t profiles_count);

// Annex-B random-access inspection. Returns -1 for unknown framing, 0 for
// recognizable non-random-access data, and 1 for a standalone random-access NAL.
CHIAKI_EXPORT int chiaki_video_random_access(const uint8_t *data, size_t size, ChiakiCodec codec);

// Called on the same network receive thread, including during UDP idle periods.
CHIAKI_EXPORT void chiaki_video_receiver_tick(ChiakiVideoReceiver *receiver, uint64_t now_ms);
CHIAKI_EXPORT void chiaki_video_receiver_av_packet(ChiakiVideoReceiver *video_receiver, ChiakiTakionAVPacket *packet);

static inline ChiakiVideoReceiver *chiaki_video_receiver_new(struct chiaki_session_t *session, ChiakiPacketStats *packet_stats)
{
	ChiakiVideoReceiver *video_receiver = CHIAKI_NEW(ChiakiVideoReceiver);
	if(!video_receiver)
		return NULL;
	chiaki_video_receiver_init(video_receiver, session, packet_stats);
	return video_receiver;
}

static inline void chiaki_video_receiver_free(ChiakiVideoReceiver *video_receiver)
{
	if(!video_receiver)
		return;
	chiaki_video_receiver_fini(video_receiver);
	free(video_receiver);
}

#ifdef __cplusplus
}
#endif

#endif // CHIAKI_VIDEORECEIVER_H
