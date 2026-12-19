// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <chiaki/videoreceiver.h>
#include <chiaki/session.h>
#include <chiaki/time.h>

#include <string.h>



CHIAKI_EXPORT void chiaki_video_receiver_init(ChiakiVideoReceiver *video_receiver, struct chiaki_session_t *session, ChiakiPacketStats *packet_stats)
{
	video_receiver->session = session;
	video_receiver->log = session->log;
	memset(video_receiver->profiles, 0, sizeof(video_receiver->profiles));
	video_receiver->profiles_count = 0;
	video_receiver->profile_cur = -1;

	video_receiver->next_index = -1;
	video_receiver->newest_index = 0;
	video_receiver->gap_waiting = false;
	video_receiver->gap_since_ms = 0;
	video_receiver->recovery_sent = false;
	memset(video_receiver->slots, 0, sizeof(video_receiver->slots));
	for(size_t i = 0; i < CHIAKI_VIDEO_WINDOW_SLOTS; i++)
		chiaki_frame_processor_init(&video_receiver->slots[i].processor, video_receiver->log);
	video_receiver->packet_stats = packet_stats;
	memset(&video_receiver->telemetry, 0, sizeof(video_receiver->telemetry));
	video_receiver->waiting_for_keyframe = false;
	video_receiver->last_recovery_request_ms = 0;
	video_receiver->recovery_started_ms = 0;
}

CHIAKI_EXPORT void chiaki_video_receiver_fini(ChiakiVideoReceiver *video_receiver)
{
	for(size_t i=0; i<video_receiver->profiles_count; i++)
		free(video_receiver->profiles[i].header);
	for(size_t i = 0; i < CHIAKI_VIDEO_WINDOW_SLOTS; i++)
		chiaki_frame_processor_fini(&video_receiver->slots[i].processor);
}

CHIAKI_EXPORT void chiaki_video_receiver_stream_info(ChiakiVideoReceiver *video_receiver, ChiakiVideoProfile *profiles, size_t profiles_count)
{
	if(video_receiver->profiles_count > 0 || profiles_count > CHIAKI_VIDEO_PROFILES_MAX || !profiles_count)
	{
		CHIAKI_LOGE(video_receiver->log, "Invalid or duplicate video profiles");
		// The caller transfers header ownership even when rejecting the profile list.
		for(size_t i = 0; i < profiles_count && i < CHIAKI_VIDEO_PROFILES_MAX; i++)
			free(profiles[i].header);
		return;
	}

	memcpy(video_receiver->profiles, profiles, profiles_count * sizeof(ChiakiVideoProfile));
	video_receiver->profiles_count = profiles_count;

	CHIAKI_LOGI(video_receiver->log, "Video Profiles:");
	for(size_t i=0; i<video_receiver->profiles_count; i++)
	{
		ChiakiVideoProfile *profile = &video_receiver->profiles[i];
		CHIAKI_LOGI(video_receiver->log, "  %zu: %ux%u", i, profile->width, profile->height);
		//chiaki_log_hexdump(video_receiver->log, CHIAKI_LOG_DEBUG, profile->header, profile->header_sz);
	}
}

static void publish_telemetry(ChiakiVideoReceiver *receiver)
{
	if(receiver->session->video_telemetry_cb)
		receiver->session->video_telemetry_cb(&receiver->telemetry, receiver->session->video_telemetry_cb_user);
}

static void request_recovery(ChiakiVideoReceiver *receiver, ChiakiSeqNum16 first, ChiakiSeqNum16 last)
{
	uint64_t now = chiaki_time_now_monotonic_ms();
	bool ps5 = receiver->session->connect_info.ps5;
	// PS4 may use intra-refresh: keep delivering complete access units after a
	// loss, instead of waiting for an IDR that may never arrive. Still tell the
	// host about the lost range. Protect the control channel from request storms.
	uint64_t interval_ms = ps5 ? 500 : 100;
	if(!receiver->recovery_sent || now - receiver->last_recovery_request_ms >= interval_ms)
	{
		receiver->recovery_sent = true;
		receiver->last_recovery_request_ms = now;
		stream_connection_send_corrupt_frame(&receiver->session->stream_connection, first, last);
	}
	if(ps5)
	{
		if(!receiver->waiting_for_keyframe)
			receiver->recovery_started_ms = now;
		receiver->waiting_for_keyframe = true;
	}
}

CHIAKI_EXPORT int chiaki_video_random_access(const uint8_t *data, size_t size, ChiakiCodec codec)
{
	if(!data || size < 4)
		return -1;
	bool recognized = false;
	for(size_t i = 0; i <= size - 4; i++)
	{
		if(data[i] || data[i+1] || data[i+2] != 1)
			continue;
		uint8_t header = data[i+3];
		// A 4-byte start code is recognized at its second zero.
		if(header & 0x80)
			continue;
		if(chiaki_codec_is_h265(codec))
		{
			if(size - i < 5 || !(data[i+4] & 7))
				continue;
			unsigned int nal = (header >> 1) & 0x3f;
			recognized = true;
			if(nal >= 16 && nal <= 21) return 1; // BLA, IDR or CRA
		}
		else
		{
			unsigned int nal = header & 0x1f;
			if(nal == 0 || nal > 23) continue;
			recognized = true;
			if(nal == 5) return 1; // IDR
		}
	}
	return recognized ? 0 : -1;
}

// Packet processing and the deadline tick are serialized by the Takion receiver.
static ChiakiVideoFrameSlot *find_slot(ChiakiVideoReceiver *receiver, ChiakiSeqNum16 index)
{
	for(size_t i = 0; i < CHIAKI_VIDEO_WINDOW_SLOTS; i++)
		if(receiver->slots[i].active && receiver->slots[i].index == index)
			return &receiver->slots[i];
	return NULL;
}

static void retire_slot(ChiakiVideoReceiver *receiver, ChiakiVideoFrameSlot *slot)
{
	ChiakiFrameProcessor *fp = &slot->processor;
	if(fp->frame_valid)
	{
		uint64_t received = fp->units_source_received + fp->units_fec_received;
		uint64_t expected = fp->units_source_expected + fp->units_fec_expected;
		receiver->telemetry.units_received += received;
		receiver->telemetry.units_lost += expected > received ? expected - received : 0;
		if(receiver->packet_stats)
			chiaki_frame_processor_report_packet_stats(fp, receiver->packet_stats);
	}
	slot->active = false; // retain allocation for the next frame
}

static void commit_slot(ChiakiVideoReceiver *receiver, ChiakiVideoFrameSlot *slot)
{
	uint8_t *frame = NULL;
	size_t size = 0;
	ChiakiFrameProcessorFlushResult result = chiaki_frame_processor_flush(&slot->processor, &frame, &size);
	slot->committed = true;
	if(!size || (result != CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_SUCCESS &&
			result != CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS))
	{
		receiver->telemetry.frames_incomplete++;
		goto lost;
	}
	if(result == CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS)
		receiver->telemetry.frames_fec_recovered++;

	// Headers must follow decoder presentation order, not UDP arrival order.
	if(receiver->profile_cur != slot->profile)
	{
		ChiakiVideoProfile *profile = &receiver->profiles[slot->profile];
		if(receiver->session->video_sample_cb &&
				!receiver->session->video_sample_cb(profile->header, profile->header_sz,
					receiver->session->video_sample_cb_user))
		{
			receiver->profile_cur = -1;
			receiver->telemetry.frames_decoder_rejected++;
			goto lost;
		}
		receiver->profile_cur = slot->profile;
		receiver->telemetry.width = profile->width;
		receiver->telemetry.height = profile->height;
	}

	// Retain the existing PS5 reference recovery behavior. PS4 never feeds
	// incomplete frames but relies on the host's intra-refresh / decoder concealment.
	if(receiver->waiting_for_keyframe &&
			chiaki_video_random_access(frame, size, receiver->session->connect_info.video_profile.codec) == 0 &&
			chiaki_time_now_monotonic_ms() - receiver->recovery_started_ms < 1500)
	{
		receiver->telemetry.frames_recovery_skipped++;
		receiver->telemetry.frames_dropped++;
		request_recovery(receiver, slot->index, slot->index);
		return;
	}
	if(receiver->session->video_sample_cb &&
			!receiver->session->video_sample_cb(frame, size, receiver->session->video_sample_cb_user))
	{
		receiver->telemetry.frames_decoder_rejected++;
		goto lost;
	}
	receiver->waiting_for_keyframe = false;
	return;

lost:
	receiver->telemetry.frames_dropped++;
	request_recovery(receiver, slot->index, slot->index);
}

// Keep at most two frame intervals of state. Good frames are delivered as soon
// as decodable; waiting is only introduced when a frame is incomplete or absent
// AND a newer frame has arrived. A 12 ms grace period covers short Wi-Fi bursts.
static void drain(ChiakiVideoReceiver *receiver, uint64_t now)
{
	while(receiver->next_index >= 0)
	{
		ChiakiSeqNum16 index = (ChiakiSeqNum16)receiver->next_index;
		ChiakiVideoFrameSlot *slot = find_slot(receiver, index);
		if(slot && (!slot->processor.frame_valid || chiaki_frame_processor_flush_possible(&slot->processor)))
		{
			commit_slot(receiver, slot);
			receiver->next_index = (ChiakiSeqNum16)(index + 1);
			receiver->gap_waiting = false;
			continue;
		}
		if(!chiaki_seq_num_16_gt(receiver->newest_index, index))
		{
			receiver->gap_waiting = false;
			break;
		}
		uint16_t ahead = (uint16_t)(receiver->newest_index - index);
		if(!receiver->gap_waiting)
		{
			receiver->gap_waiting = true;
			receiver->gap_since_ms = now;
		}
		bool expired = now - receiver->gap_since_ms >= CHIAKI_VIDEO_REORDER_MS;
		if(ahead < 2 && !expired)
			break;
		if(slot)
		{
			commit_slot(receiver, slot); // try FEC; never submit partial compressed data
			receiver->next_index = (ChiakiSeqNum16)(index + 1);
		}
		else
		{
			// A discontinuity can span thousands of frames. Jump directly to
			// the nearest buffered frame or the end of the reorder window.
			uint16_t missing = expired ? ahead : ahead - 1;
			for(size_t i = 0; i < CHIAKI_VIDEO_WINDOW_SLOTS; i++)
			{
				ChiakiVideoFrameSlot *candidate = &receiver->slots[i];
				if(candidate->active && !candidate->committed && chiaki_seq_num_16_gt(candidate->index, index))
				{
					uint16_t distance = (uint16_t)(candidate->index - index);
					if(distance < missing)
						missing = distance;
				}
			}
			receiver->telemetry.frames_missing += missing;
			receiver->telemetry.frames_dropped += missing;
			request_recovery(receiver, index, (ChiakiSeqNum16)(index + missing - 1));
			receiver->next_index = (ChiakiSeqNum16)(index + missing);
		}
		// Preserve the existing deadline for a burst of pending gaps.
	}
	for(size_t i = 0; i < CHIAKI_VIDEO_WINDOW_SLOTS; i++)
	{
		ChiakiVideoFrameSlot *slot = &receiver->slots[i];
		if(slot->active && slot->committed && chiaki_seq_num_16_gt(receiver->newest_index, slot->index) &&
				(uint16_t)(receiver->newest_index - slot->index) >= 2)
			retire_slot(receiver, slot); // include late parity in loss accounting
	}
}

CHIAKI_EXPORT void chiaki_video_receiver_tick(ChiakiVideoReceiver *receiver, uint64_t now_ms)
{
	if(!receiver || !receiver->gap_waiting || now_ms - receiver->gap_since_ms < CHIAKI_VIDEO_REORDER_MS)
		return;
	drain(receiver, now_ms);
	publish_telemetry(receiver);
}

CHIAKI_EXPORT void chiaki_video_receiver_av_packet(ChiakiVideoReceiver *receiver, ChiakiTakionAVPacket *packet)
{
	if(!receiver || !packet)
		return;
	if(packet->adaptive_stream_index >= receiver->profiles_count)
	{
		receiver->telemetry.units_rejected++;
		publish_telemetry(receiver);
		return;
	}
	uint64_t now = chiaki_time_now_monotonic_ms();
	ChiakiSeqNum16 index = packet->frame_index;
	if(receiver->next_index < 0)
	{
		receiver->next_index = index;
		receiver->newest_index = index;
	}
	int32_t before_next = receiver->next_index;
	bool new_frame = false;
	ChiakiVideoFrameSlot *slot = find_slot(receiver, index);
	if(!slot && (chiaki_seq_num_16_lt(index, (ChiakiSeqNum16)receiver->next_index) ||
			(!chiaki_seq_num_16_gt(index, receiver->newest_index) && index != receiver->newest_index &&
			!chiaki_seq_num_16_lt(index, receiver->newest_index))))
	{
		receiver->telemetry.units_too_late++;
		publish_telemetry(receiver);
		return;
	}
	if(chiaki_seq_num_16_gt(index, receiver->newest_index))
	{
		receiver->newest_index = index;
		// Free frames outside the window before allocating. Do not prematurely
		// expire the grace period for the immediately preceding frame.
		if((uint16_t)(index - (ChiakiSeqNum16)receiver->next_index) >= 2)
			drain(receiver, now);
	}
	if(!slot)
	{
		for(size_t i = 0; i < CHIAKI_VIDEO_WINDOW_SLOTS; i++)
			if(!receiver->slots[i].active)
			{
				slot = &receiver->slots[i];
				break;
			}
		if(!slot)
		{
			receiver->telemetry.units_rejected++;
			publish_telemetry(receiver);
			return;
		}
		slot->active = true;
		new_frame = true;
		slot->committed = false;
		slot->index = index;
		slot->profile = packet->adaptive_stream_index;
		receiver->telemetry.frames_seen++;
		chiaki_frame_processor_alloc_frame(&slot->processor, packet);
	}
	if(slot->profile != packet->adaptive_stream_index ||
			chiaki_frame_processor_put_unit(&slot->processor, packet) != CHIAKI_ERR_SUCCESS)
		receiver->telemetry.units_rejected++;
	else
	{
		receiver->telemetry.payload_bytes += packet->data_size;
		if(index != receiver->newest_index)
			receiver->telemetry.units_reordered++;
	}
	drain(receiver, now);
	if(new_frame || receiver->next_index != before_next)
		publish_telemetry(receiver);
}
