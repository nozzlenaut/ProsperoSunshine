// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef CHIAKI_JNI_VIDEO_DECODER_H
#define CHIAKI_JNI_VIDEO_DECODER_H

#include <jni.h>
#include <stdatomic.h>

#include <chiaki/thread.h>
#include <chiaki/log.h>

typedef struct AMediaCodec AMediaCodec;
typedef struct ANativeWindow ANativeWindow;

typedef struct android_chiaki_video_decoder_t
{
	ChiakiLog *log;
	ChiakiMutex lifecycle_mutex; // serializes creation and teardown
	ChiakiMutex codec_mutex; // protects codec access and stop flag
	AMediaCodec *codec;
	ANativeWindow *window;
	uint64_t timestamp_cur;
	atomic_uint_fast64_t output_frames;
	atomic_uint_fast64_t output_delay_us;
	atomic_uint_fast64_t input_drops;
	atomic_uint_fast64_t input_wait_us;
	atomic_uint_fast64_t input_attempts;
	atomic_bool low_latency_active;
    atomic_uint_fast64_t pacing_wait_us;
    atomic_uint_fast64_t ready_interval_error_us;
    atomic_uint_fast64_t ready_long_gaps;
    atomic_uint_fast64_t pacing_resyncs;
    uint32_t target_fps;
	ChiakiThread output_thread;
	bool output_thread_started;
	bool shutdown_output;
	int32_t target_width;
	int32_t target_height;
	ChiakiCodec target_codec;
} AndroidChiakiVideoDecoder;

ChiakiErrorCode android_chiaki_video_decoder_init(AndroidChiakiVideoDecoder *decoder, ChiakiLog *log, int32_t target_width, int32_t target_height, ChiakiCodec codec, uint32_t fps);
void android_chiaki_video_decoder_fini(AndroidChiakiVideoDecoder *decoder);
bool android_chiaki_video_decoder_set_surface(AndroidChiakiVideoDecoder *decoder, JNIEnv *env, jobject surface, const char *low_latency_decoder);
bool android_chiaki_video_decoder_video_sample(uint8_t *buf, size_t buf_size, void *user);

#endif

