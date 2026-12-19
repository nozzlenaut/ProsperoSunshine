// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include <munit.h>
#include <chiaki/frameprocessor.h>
#include <chiaki/video.h>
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

MunitTest tests_frameprocessor[] = {
	{ "/bounds", test_bounds, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/late-and-missing", test_late_and_missing, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ "/fec-padding", test_fec_padding, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL },
	{ NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL }
};
