// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>
#include <chiaki/frameprocessor.h>
#include <chiaki/video.h>
#include <chiaki/videoreceiver.h>
#include <chiaki/packetstats.h>
#include <chiaki/session.h>
#include <chiaki/time.h>
#include <chiaki/audioreceiver.h>
#include <string.h>
#include "test_log.h"

static MunitResult test_bounds(const MunitParameter params[], void *user)
{
	ChiakiFrameProcessor processor;
	chiaki_frame_processor_init(&processor, get_test_log());
	uint8_t unit[] = {0, 0, 0xab, 0xcd};
	ChiakiTakionAVPacket packet = {
		.is_video = true, .units_in_frame_total = 1, .units_in_frame_fec = 0,
		.unit_index = 0, .data = unit, .data_size = sizeof(unit),
	};

	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	packet.unit_index = 1; // exactly one past the end
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), !=, CHIAKI_ERR_SUCCESS);
	packet.unit_index = 0;
	packet.units_in_frame_total = 2;
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), !=, CHIAKI_ERR_SUCCESS);
	packet.units_in_frame_total = 1;
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_true(chiaki_frame_processor_flush_possible(&processor));

	uint8_t *frame = NULL;
	size_t size = 0;
	munit_assert_int(chiaki_frame_processor_flush(&processor, &frame, &size), ==, CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_SUCCESS);
	munit_assert_size(size, ==, 2);
	munit_assert_memory_equal(2, frame, unit + 2);
	for(size_t i = 0; i < CHIAKI_VIDEO_BUFFER_PADDING_SIZE; i++)
		munit_assert_uint8(frame[size + i], ==, 0);
	munit_assert_false(chiaki_frame_processor_flush_possible(&processor));
	munit_assert_int(chiaki_frame_processor_flush(&processor, &frame, &size), ==, CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FAILED);
	munit_assert_null(frame);
	munit_assert_size(size, ==, 0);

	// Invalid frame dimensions must not reuse the previous frame.
	packet.units_in_frame_fec = 1;
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), !=, CHIAKI_ERR_SUCCESS);
	packet.units_in_frame_fec = 0;
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), !=, CHIAKI_ERR_SUCCESS);
	munit_assert_false(chiaki_frame_processor_flush_possible(&processor));

	packet.data_size = 1;
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), !=, CHIAKI_ERR_SUCCESS);
	packet.data_size = sizeof(unit);
	packet.data = NULL;
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), !=, CHIAKI_ERR_SUCCESS);
	chiaki_frame_processor_fini(&processor);
	return MUNIT_OK;
}

static MunitResult test_late_and_missing(const MunitParameter params[], void *user)
{
	ChiakiFrameProcessor processor;
	chiaki_frame_processor_init(&processor, get_test_log());
	munit_assert_uint64(chiaki_stream_stats_bitrate(&processor.stream_stats, 60), ==, 0);
	uint8_t unit[] = {0, 0, 0x11, 0x22};
	ChiakiTakionAVPacket packet = {
		.is_video = true, .units_in_frame_total = 2, .units_in_frame_fec = 0,
		.unit_index = 0, .data = unit, .data_size = sizeof(unit),
	};
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	uint8_t *frame = NULL;
	size_t size = 0;
	munit_assert_int(chiaki_frame_processor_flush(&processor, &frame, &size), ==, CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_FAILED);
	munit_assert_size(size, ==, 2);
	// Late units may be counted but must not overwrite a compacted frame.
	packet.unit_index = 1;
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_uint(processor.units_source_received, ==, 2);
	munit_assert_memory_equal(2, frame, unit + 2);
	for(size_t i = 0; i < CHIAKI_VIDEO_BUFFER_PADDING_SIZE; i++)
		munit_assert_uint8(frame[size + i], ==, 0);
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), !=, CHIAKI_ERR_SUCCESS);
	chiaki_frame_processor_fini(&processor);
	return MUNIT_OK;
}

// With one data unit and one parity unit, the Cauchy matrix coefficient is
// one; a parity packet therefore contains the original data bytes.
static MunitResult test_fec_padding(const MunitParameter params[], void *user)
{
	ChiakiFrameProcessor processor;
	chiaki_frame_processor_init(&processor, get_test_log());
	uint8_t parity[16] = {0, 12, 0xab, 0xcd};
	ChiakiTakionAVPacket packet = {
		.is_video = true, .units_in_frame_total = 2, .units_in_frame_fec = 1,
		.unit_index = 1, .data = parity, .data_size = sizeof(parity),
	};
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	uint8_t *frame = NULL;
	size_t size = 0;
	munit_assert_int(chiaki_frame_processor_flush(&processor, &frame, &size), ==, CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FEC_SUCCESS);
	munit_assert_size(size, ==, 2);
	munit_assert_memory_equal(size, frame, parity + 2);
	// A recovered source with impossible padding must not be submitted.
	parity[1] = 15;
	munit_assert_int(chiaki_frame_processor_alloc_frame(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_frame_processor_put_unit(&processor, &packet), ==, CHIAKI_ERR_SUCCESS);
	munit_assert_int(chiaki_frame_processor_flush(&processor, &frame, &size), ==, CHIAKI_FRAME_PROCESSOR_FLUSH_RESULT_FAILED);
	munit_assert_null(frame);
	munit_assert_size(size, ==, 0);
	chiaki_frame_processor_fini(&processor);
	return MUNIT_OK;
}

static MunitResult test_random_access(const MunitParameter params[], void *user)
{
	uint8_t avc_idr[] = {0,0,0,1,0x65,0x55};
	uint8_t avc_pred[] = {0,0,1,0x41,0x22};
	uint8_t hevc_idr[] = {0,0,1,0x26,0x01,0xaa};
	uint8_t hevc_pred[] = {0,0,0,1,0x02,0x01,0xbb};
	uint8_t unknown[] = {0,0,0,3,0x41,0x22};
	munit_assert_int(chiaki_video_random_access(avc_idr, sizeof(avc_idr), CHIAKI_CODEC_H264), ==, 1);
	munit_assert_int(chiaki_video_random_access(avc_pred, sizeof(avc_pred), CHIAKI_CODEC_H264), ==, 0);
	munit_assert_int(chiaki_video_random_access(hevc_idr, sizeof(hevc_idr), CHIAKI_CODEC_H265), ==, 1);
	munit_assert_int(chiaki_video_random_access(hevc_pred, sizeof(hevc_pred), CHIAKI_CODEC_H265), ==, 0);
	munit_assert_int(chiaki_video_random_access(unknown, sizeof(unknown), CHIAKI_CODEC_H264), ==, -1);
	munit_assert_int(chiaki_video_random_access(avc_idr, 3, CHIAKI_CODEC_H264), ==, -1);
	return MUNIT_OK;
}

static MunitResult test_sequence_stats(const MunitParameter params[], void *user)
{
	ChiakiPacketStats stats;
	uint64_t received = 0, lost = 0;
	munit_assert_int(chiaki_packet_stats_init(&stats), ==, CHIAKI_ERR_SUCCESS);
	chiaki_packet_stats_push_seq(&stats, 65534);
	chiaki_packet_stats_push_seq(&stats, 65535);
	chiaki_packet_stats_push_seq(&stats, 0);
	chiaki_packet_stats_push_seq(&stats, 2); // one missing sequence across wrap
	chiaki_packet_stats_get(&stats, true, &received, &lost);
	munit_assert_uint64(received, ==, 4);
	munit_assert_uint64(lost, ==, 1);
	chiaki_packet_stats_push_seq(&stats, 3);
	chiaki_packet_stats_push_seq(&stats, 3);
	chiaki_packet_stats_get(&stats, true, &received, &lost);
	munit_assert_uint64(received, ==, 1);
	munit_assert_uint64(lost, ==, 0); // duplicate must not fabricate losses
	chiaki_packet_stats_fini(&stats);
	return MUNIT_OK;
}

typedef struct
{
	uint8_t bytes[32];
	size_t size;
} VideoTrace;

static bool trace_video(uint8_t *buf, size_t size, void *user)
{
	VideoTrace *trace = user;
	munit_assert_size(trace->size + size, <=, sizeof(trace->bytes));
	memcpy(trace->bytes + trace->size, buf, size);
	trace->size += size;
	return true;
}

static void send_video_unit(ChiakiVideoReceiver *receiver, uint16_t frame, uint16_t index,
		uint16_t total, uint16_t fec, uint8_t marker)
{
	uint8_t data[] = { 0, 0, marker };
	ChiakiTakionAVPacket packet = {
		.is_video = true, .frame_index = frame, .unit_index = index,
		.units_in_frame_total = total, .units_in_frame_fec = fec,
		.data = data, .data_size = sizeof(data)
	};
	chiaki_video_receiver_av_packet(receiver, &packet);
}

static void init_video_trace(ChiakiSession *session, ChiakiVideoReceiver *receiver, VideoTrace *trace)
{
	memset(session, 0, sizeof(*session));
	session->log = get_test_log();
	chiaki_session_set_video_sample_cb(session, trace_video, trace);
	chiaki_video_receiver_init(receiver, session, NULL);
	// No socket or codec is needed to exercise frame order.
	receiver->profiles_count = 1;
	receiver->profile_cur = 0;
}

static MunitResult test_video_reorder(const MunitParameter params[], void *user)
{
	ChiakiSession session;
	ChiakiVideoReceiver receiver;
	VideoTrace trace = { 0 };
	init_video_trace(&session, &receiver, &trace);
	// The last packet of a frame arrives AFTER the first packet of the next
	// frame, across rollover. Output must still be AB then C.
	send_video_unit(&receiver, 65535, 0, 2, 0, 'A');
	send_video_unit(&receiver, 0, 0, 1, 0, 'C');
	munit_assert_size(trace.size, ==, 0);
	send_video_unit(&receiver, 65535, 1, 2, 0, 'B');
	munit_assert_size(trace.size, ==, 3);
	munit_assert_memory_equal(3, trace.bytes, "ABC");
	munit_assert_uint64(receiver.telemetry.frames_dropped, ==, 0);
	munit_assert_uint64(receiver.telemetry.units_reordered, ==, 1);
	// FEC arriving after playback should contribute to the packet counts,
	// not be mistaken for packet loss or submitted twice.
	send_video_unit(&receiver, 1, 0, 2, 1, 'D');
	send_video_unit(&receiver, 2, 0, 1, 0, 'E');
	send_video_unit(&receiver, 1, 1, 2, 1, 'P');
	send_video_unit(&receiver, 3, 0, 1, 0, 'F');
	munit_assert_size(trace.size, ==, 6);
	munit_assert_memory_equal(6, trace.bytes, "ABCDEF");
	munit_assert_uint64(receiver.telemetry.units_lost, ==, 0);
	munit_assert_uint64(receiver.telemetry.frames_dropped, ==, 0);
	chiaki_video_receiver_fini(&receiver);
	return MUNIT_OK;
}

static MunitResult test_video_deadline(const MunitParameter params[], void *user)
{
	ChiakiSession session;
	ChiakiVideoReceiver receiver;
	VideoTrace trace = { 0 };
	init_video_trace(&session, &receiver, &trace);
	// Suppress real network requests: the test exercises assembly/decoder
	// delivery in isolation, and intentionally uses no connected Takion.
	receiver.recovery_sent = true;
	receiver.last_recovery_request_ms = chiaki_time_now_monotonic_ms();
	send_video_unit(&receiver, 10, 0, 2, 0, 'A');
	send_video_unit(&receiver, 11, 0, 1, 0, 'B');
	munit_assert_size(trace.size, ==, 0);
	chiaki_video_receiver_tick(&receiver, receiver.gap_since_ms + CHIAKI_VIDEO_REORDER_MS);
	munit_assert_size(trace.size, ==, 1);
	munit_assert_uint8(trace.bytes[0], ==, 'B');
	munit_assert_uint64(receiver.telemetry.frames_incomplete, ==, 1);
	munit_assert_false(receiver.waiting_for_keyframe); // PS4 never waits for an IDR
	// Frame 12 is entirely absent; 13 must not remain frozen.
	send_video_unit(&receiver, 13, 0, 1, 0, 'D');
	chiaki_video_receiver_tick(&receiver, receiver.gap_since_ms + CHIAKI_VIDEO_REORDER_MS);
	munit_assert_size(trace.size, ==, 2);
	munit_assert_memory_equal(2, trace.bytes, "BD");
	munit_assert_uint64(receiver.telemetry.frames_missing, ==, 1);
	munit_assert_uint64(receiver.telemetry.frames_dropped, ==, 2);
	// A packet arriving beyond the window must not rewind the decoder.
	send_video_unit(&receiver, 10, 1, 2, 0, 'X');
	munit_assert_uint64(receiver.telemetry.units_too_late, ==, 1);
	munit_assert_size(trace.size, ==, 2);
	chiaki_video_receiver_fini(&receiver);
	return MUNIT_OK;
}

static void trace_audio(uint8_t *buf, size_t size, void *user)
{
	trace_video(buf, size, user);
}

static MunitResult test_audio_redundancy(const MunitParameter params[], void *user)
{
	ChiakiSession session = { 0 };
	ChiakiAudioReceiver receiver;
	VideoTrace trace = { 0 };
	session.log = get_test_log();
	session.audio_sink.frame_cb = trace_audio;
	session.audio_sink.user = &trace;
	munit_assert_int(chiaki_audio_receiver_init(&receiver, &session, NULL), ==, CHIAKI_ERR_SUCCESS);
	uint8_t data[] = { 'A', 'B' };
	ChiakiTakionAVPacket packet = {
		.codec = 5, .frame_index = 1, .units_in_frame_total = 1,
		.units_in_frame_fec = 0x101, .data = data, .data_size = 1
	};
	chiaki_audio_receiver_av_packet(&receiver, &packet);
	// Frame 2 was lost. The next packet contains frame 3 followed by frame 2.
	packet.frame_index = 3;
	packet.units_in_frame_total = 2;
	packet.units_in_frame_fec = 0x111;
	packet.data_size = 2;
	data[0] = 'C';
	chiaki_audio_receiver_av_packet(&receiver, &packet);
	chiaki_audio_receiver_av_packet(&receiver, &packet); // retransmitted copy
	munit_assert_size(trace.size, ==, 3);
	munit_assert_memory_equal(3, trace.bytes, "ABC");
	// The same ordering must hold at the 16-bit wrap boundary.
	receiver.frame_index_startup = false;
	receiver.frame_index_prev = 65534;
	packet.frame_index = 0;
	data[0] = 'E';
	data[1] = 'D';
	chiaki_audio_receiver_av_packet(&receiver, &packet);
	munit_assert_size(trace.size, ==, 5);
	munit_assert_memory_equal(5, trace.bytes, "ABCDE");
	chiaki_audio_receiver_fini(&receiver);
	return MUNIT_OK;
}

MunitTest tests_frameprocessor[] = {
	{ "/audio-redundancy", test_audio_redundancy, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/video-reorder", test_video_reorder, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/video-deadline", test_video_deadline, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/bounds", test_bounds, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/late-and-missing", test_late_and_missing, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/fec-padding", test_fec_padding, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/random-access", test_random_access, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/sequence-stats", test_sequence_stats, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};
