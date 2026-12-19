// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <chiaki/videoreceiver.h>
#include <chiaki/session.h>
#include <chiaki/time.h>

#include <string.h>

static ChiakiErrorCode chiaki_video_receiver_flush_frame(ChiakiVideoReceiver *video_receiver);

CHIAKI_EXPORT void chiaki_video_receiver_init(ChiakiVideoReceiver *video_receiver, struct chiaki_session_t *session, ChiakiPacketStats *packet_stats)
{
	video_receiver->session = session;
	video_receiver->log = session->log;
	memset(video_receiver->profiles, 0, sizeof(video_receiver->profiles));
	video_receiver->profiles_count = 0;
	video_receiver->profile_cur = -1;

	video_receiver->frame_index_cur = -1;
	video_receiver->frame_index_prev = -1;
	video_receiver->frame_index_prev_complete = 0;

	chiaki_frame_processor_init(&video_receiver->frame_processor, video_receiver->log);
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
	chiaki_frame_processor_fini(&video_receiver->frame_processor);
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
	if(!receiver->waiting_for_keyframe) receiver->recovery_started_ms = now;
	if(!receiver->waiting_for_keyframe || now - receiver->last_recovery_request_ms >= 500)
	{
		stream_connection_send_corrupt_frame(&receiver->session->stream_connection, first, last);
		receiver->last_recovery_request_ms = now;
	}
	receiver->waiting_for_keyframe = true;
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

CHIAKI_EXPORT void chiaki_video_receiver_av_packet(ChiakiVideoReceiver *video_receiver, ChiakiTakionAVPacket *packet)
{
	ChiakiSeqNum16 frame_index = packet->frame_index;
	if(video_receiver->frame_index_cur >= 0 &&
			chiaki_seq_num_16_lt(frame_index, (ChiakiSeqNum16)video_receiver->frame_index_cur))
		return;
	if(packet->adaptive_stream_index >= video_receiver->profiles_count)
		return;

	if(video_receiver->frame_index_cur < 0 ||
			chiaki_seq_num_16_gt(frame_index, (ChiakiSeqNum16)video_receiver->frame_index_cur))
	{
		if(video_receiver->frame_processor.frame_valid)
		{
			ChiakiFrameProcessor *fp = &video_receiver->frame_processor;
			uint64_t received = fp->units_source_received + fp->units_fec_received;
			uint64_t expected = fp->units_source_expected + fp->units_fec_expected;
			video_receiver->telemetry.units_received += received;
			video_receiver->telemetry.units_lost += expected > received ? expected - received : 0;
		}
		if(video_receiver->packet_stats)
			chiaki_frame_processor_report_packet_stats(&video_receiver->frame_processor, video_receiver->packet_stats);
		if(video_receiver->frame_index_cur >= 0)
		{
			if(video_receiver->frame_index_prev != video_receiver->frame_index_cur)
				chiaki_video_receiver_flush_frame(video_receiver);
			ChiakiSeqNum16 expected = (ChiakiSeqNum16)(video_receiver->frame_index_cur + 1);
			if(chiaki_seq_num_16_gt(frame_index, expected))
			{
				video_receiver->telemetry.frames_dropped += (ChiakiSeqNum16)(frame_index - expected);
				request_recovery(video_receiver, expected, (ChiakiSeqNum16)(frame_index - 1));
			}
		}

		video_receiver->frame_index_cur = frame_index;
		video_receiver->telemetry.frames_seen++;
		ChiakiErrorCode err = chiaki_frame_processor_alloc_frame(&video_receiver->frame_processor, packet);
		if(err != CHIAKI_ERR_SUCCESS)
		{
			video_receiver->frame_index_prev = frame_index;
			video_receiver->telemetry.frames_dropped++;
			request_recovery(video_receiver, frame_index, frame_index);
			publish_telemetry(video_receiver);
			return;
		}

		// Prior profile is flushed before changing the decoder header.
		if(video_receiver->profile_cur != packet->adaptive_stream_index)
		{
			ChiakiVideoProfile *profile = video_receiver->profiles + packet->adaptive_stream_index;
			if(video_receiver->session->video_sample_cb &&
					!video_receiver->session->video_sample_cb(profile->header, profile->header_sz, video_receiver->session->video_sample_cb_user))
			{
				video_receiver->profile_cur = -1;
				video_receiver->frame_processor.frame_valid = false;
				video_receiver->frame_index_prev = frame_index;
				video_receiver->telemetry.frames_dropped++;
				request_recovery(video_receiver, frame_index, frame_index);
				publish_telemetry(video_receiver);
				return;
			}
			video_receiver->profile_cur = packet->adaptive_stream_index;
			video_receiver->telemetry.width = profile->width;
			video_receiver->telemetry.height = profile->height;
			CHIAKI_LOGI(video_receiver->log, "Switched to profile %d, resolution: %ux%u", video_receiver->profile_cur, profile->width, profile->height);
		}
		publish_telemetry(video_receiver);
	}

	if(frame_index != (ChiakiSeqNum16)video_receiver->frame_index_cur ||
			!video_receiver->frame_processor.frame_valid ||
			video_receiver->profile_cur != packet->adaptive_stream_index)
		return;
	if(chiaki_frame_processor_put_unit(&video_receiver->frame_processor, packet) != CHIAKI_ERR_SUCCESS)
		return;
	video_receiver->telemetry.payload_bytes += packet->data_size;
	if(video_receiver->frame_index_cur != video_receiver->frame_index_prev &&
			chiaki_frame_processor_flush_possible(&video_receiver->frame_processor))
		chiaki_video_receiver_flush_frame(video_receiver);
}

static ChiakiErrorCode chiaki_video_receiver_flush_frame(ChiakiVideoReceiver *video_receiver)
{
	uint8_t *frame = NULL;
	size_t frame_size = 0;
	ChiakiFrameProcessorFlushResult result = chiaki_frame_processor_flush(&video_receiver->frame_processor, &frame, &frame_size);
	video_receiver->frame_index_prev = video_receiver->frame_index_cur;
	ChiakiSeqNum16 index = (ChiakiSeqNum16)video_receiver->frame_index_cur;

	// Never feed known incomplete compressed frames into the decoder. Once a
	// reference is lost, skip recognized dependent frames until random access.
	bool ok = frame_size && (result == CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_SUCCESS ||
			result == CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS);
	if(ok && video_receiver->waiting_for_keyframe)
	{
		ChiakiCodec codec = video_receiver->session->connect_info.ps5 ?
				video_receiver->session->connect_info.video_profile.codec : CHIAKI_CODEC_H264;
		// Unknown packing is passed through rather than freezing forever on an
		// unsupported framing. The recovery notice has already been sent.
		ok = chiaki_video_random_access(frame, frame_size, codec) != 0;
		// Some console profiles use intra-refresh instead of a recognizable IDR.
		// Avoid an endless freeze: after a bounded wait accept complete frames
		// again, but never knowingly forward a FEC-failed frame.
		if(!ok && chiaki_time_now_monotonic_ms() - video_receiver->recovery_started_ms >= 1500)
		{
			CHIAKI_LOGW(video_receiver->log, "Random-access recovery timed out; accepting complete frame");
			ok = true;
		}
	}
	if(ok && video_receiver->session->video_sample_cb)
		ok = video_receiver->session->video_sample_cb(frame, frame_size, video_receiver->session->video_sample_cb_user);
	if(ok)
	{
		video_receiver->waiting_for_keyframe = false;
		video_receiver->frame_index_prev_complete = video_receiver->frame_index_cur;
		if(result == CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS)
			video_receiver->telemetry.frames_fec_recovered++;
	}
	else
	{
		video_receiver->telemetry.frames_dropped++;
		request_recovery(video_receiver, index, index);
	}
	publish_telemetry(video_receiver);
	return ok ? CHIAKI_ERR_SUCCESS : CHIAKI_ERR_UNKNOWN;
}
