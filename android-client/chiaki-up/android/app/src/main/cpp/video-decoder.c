// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "video-decoder.h"
#include "frame-pacer.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <android/native_window_jni.h>
#include <string.h>
#include <chiaki/time.h>

#define INPUT_BUFFER_TIMEOUT_US 5000
#define OUTPUT_BUFFER_TIMEOUT_US 10000

static void *android_chiaki_video_decoder_output_thread_func(void *user);

ChiakiErrorCode android_chiaki_video_decoder_init(AndroidChiakiVideoDecoder *decoder, ChiakiLog *log, int32_t target_width, int32_t target_height, ChiakiCodec codec, uint32_t fps)
{
	decoder->log = log;
	decoder->codec = NULL;
	decoder->window = NULL;
	decoder->timestamp_cur = 0;
	atomic_init(&decoder->output_frames, 0);
	atomic_init(&decoder->output_delay_us, 0);
	atomic_init(&decoder->input_drops, 0);
	atomic_init(&decoder->input_wait_us, 0);
	atomic_init(&decoder->input_attempts, 0);
	atomic_init(&decoder->low_latency_active, false);
    atomic_init(&decoder->pacing_wait_us, 0);
    atomic_init(&decoder->ready_interval_error_us, 0);
    atomic_init(&decoder->ready_long_gaps, 0);
    atomic_init(&decoder->pacing_resyncs, 0);
    decoder->target_fps = fps == 30 ? 30 : 60;
	decoder->target_width = target_width;
	decoder->target_height = target_height;
	decoder->target_codec = codec;
	decoder->shutdown_output = true;
	decoder->output_thread_started = false;
	ChiakiErrorCode err = chiaki_mutex_init(&decoder->lifecycle_mutex, false);
	if(err != CHIAKI_ERR_SUCCESS)
		return err;
	err = chiaki_mutex_init(&decoder->codec_mutex, false);
	if(err != CHIAKI_ERR_SUCCESS)
		chiaki_mutex_fini(&decoder->lifecycle_mutex);
	return err;
}

// Caller owns lifecycle_mutex, never codec_mutex. The worker must exit before
// deleting the codec or releasing its window, even if EOS cannot be queued.
static void kill_decoder(AndroidChiakiVideoDecoder *decoder)
{
	chiaki_mutex_lock(&decoder->codec_mutex);
	decoder->shutdown_output = true;
	AMediaCodec *codec = decoder->codec;
	decoder->codec = NULL;
	chiaki_mutex_unlock(&decoder->codec_mutex);

	if(decoder->output_thread_started)
	{
		chiaki_thread_join(&decoder->output_thread, NULL);
		decoder->output_thread_started = false;
	}
	if(codec)
	{
		AMediaCodec_stop(codec);
		AMediaCodec_delete(codec);
	}
	if(decoder->window)
	{
		ANativeWindow_setFrameRate(decoder->window, 0, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
        ANativeWindow_release(decoder->window);
        decoder->window = NULL;
	}
}

void android_chiaki_video_decoder_fini(AndroidChiakiVideoDecoder *decoder)
{
	chiaki_mutex_lock(&decoder->lifecycle_mutex);
	kill_decoder(decoder);
	chiaki_mutex_unlock(&decoder->lifecycle_mutex);
	chiaki_mutex_fini(&decoder->codec_mutex);
	chiaki_mutex_fini(&decoder->lifecycle_mutex);
}

bool android_chiaki_video_decoder_set_surface(AndroidChiakiVideoDecoder *decoder, JNIEnv *env, jobject surface, const char *low_latency_decoder)
{
	bool success = false;
	chiaki_mutex_lock(&decoder->lifecycle_mutex);
	if(!surface)
	{
		kill_decoder(decoder);
		success = true;
		goto done;
	}

	ANativeWindow *window = ANativeWindow_fromSurface(env, surface);
	if(!window)
	{
		CHIAKI_LOGE(decoder->log, "Failed to acquire video surface");
		goto done;
	}

	chiaki_mutex_lock(&decoder->codec_mutex);
	if(decoder->codec && !decoder->shutdown_output)
	{
#if __ANDROID_API__ >= 23
		media_status_t r = AMediaCodec_setOutputSurface(decoder->codec, window);
		if(r == AMEDIA_OK)
		{
			ANativeWindow_setFrameRate(decoder->window, 0, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT);
            ANativeWindow_release(decoder->window);
            decoder->window = window;
            ANativeWindow_setFrameRate(window, (float)decoder->target_fps, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
			success = true;
		}
		else
		{
			CHIAKI_LOGE(decoder->log, "Failed to swap video surface: %d", (int)r);
			ANativeWindow_release(window);
		}
#else
		ANativeWindow_release(window);
#endif
		chiaki_mutex_unlock(&decoder->codec_mutex);
		goto done;
	}
	chiaki_mutex_unlock(&decoder->codec_mutex);
	kill_decoder(decoder);

	const char *mime = chiaki_codec_is_h265(decoder->target_codec) ? "video/hevc" : "video/avc";
	AMediaCodec *codec = NULL;
	bool low_latency = false;
	// Java enumerates only hardware decoders that advertise low-latency capability
	// for the requested size/rate. Fall back to the normal decoder if it rejects it.
	for(unsigned int attempt = 0; attempt < (low_latency_decoder ? 3u : 2u); attempt++)
	{
		low_latency = low_latency_decoder && attempt == 0;
		codec = low_latency ? AMediaCodec_createCodecByName(low_latency_decoder) : AMediaCodec_createDecoderByType(mime);
		if(!codec)
			continue;
		AMediaFormat *format = AMediaFormat_new();
		if(!format)
		{
			AMediaCodec_delete(codec);
			codec = NULL;
			continue;
		}
		AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
		AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, decoder->target_width);
		AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, decoder->target_height);
		if(low_latency)
			AMediaFormat_setInt32(format, "low-latency", 1);
		// Ask for room for a complete compressed access unit. Some vendor codecs
		// reject the hint, so the final generic attempt uses their default size.
		if(attempt < (low_latency_decoder ? 2u : 1u))
		{
			int64_t pixels = (int64_t)decoder->target_width * decoder->target_height;
			int64_t capacity = pixels > 2796202 ? 4194304 : pixels * 3 / 2;
			if(capacity < 524288) capacity = 524288;
			if(capacity > 4194304) capacity = 4194304;
			AMediaFormat_setInt32(format, "max-input-size", (int32_t)capacity);
		}
		media_status_t r = AMediaCodec_configure(codec, format, window, NULL, 0);
		AMediaFormat_delete(format);
		if(r == AMEDIA_OK && AMediaCodec_start(codec) == AMEDIA_OK)
			break;
		CHIAKI_LOGW(decoder->log, "Video codec configuration/start rejected (low-latency=%d)", low_latency);
		AMediaCodec_delete(codec);
		codec = NULL;
	}
	if(!codec)
	{
		CHIAKI_LOGE(decoder->log, "Failed to initialize video decoder");
		goto error_window;
	}
	atomic_store(&decoder->low_latency_active, low_latency);
	CHIAKI_LOGI(decoder->log, "Video decoder started (low-latency=%d)", low_latency);

	chiaki_mutex_lock(&decoder->codec_mutex);
	decoder->codec = codec;
	decoder->window = window;
    // Hint only: Android can retain the current refresh rate if a seamless
    // switch to the requested cadence is not supported.
    ANativeWindow_setFrameRate(window, (float)decoder->target_fps, ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
    decoder->shutdown_output = false;
	ChiakiErrorCode err = chiaki_thread_create(&decoder->output_thread, android_chiaki_video_decoder_output_thread_func, decoder);
	if(err == CHIAKI_ERR_SUCCESS)
		decoder->output_thread_started = true;
	chiaki_mutex_unlock(&decoder->codec_mutex);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		CHIAKI_LOGE(decoder->log, "Failed to create video output thread");
		kill_decoder(decoder);
	}
	else
		success = true;
	goto done;

error_window:
	ANativeWindow_release(window);
done:
	chiaki_mutex_unlock(&decoder->lifecycle_mutex);
	return success;
}

bool android_chiaki_video_decoder_video_sample(uint8_t *buf, size_t buf_size, void *user)
{
	AndroidChiakiVideoDecoder *decoder = user;
	bool success = false;
	chiaki_mutex_lock(&decoder->codec_mutex);
	if(!decoder->codec || decoder->shutdown_output || !buf || !buf_size)
		goto done;

	// Submit each complete access unit atomically, rather than handing an
	// unflagged fragment to the hardware decoder. A lost frame triggers recovery.
	uint64_t started = chiaki_time_now_monotonic_us();
	ssize_t index = AMediaCodec_dequeueInputBuffer(decoder->codec, INPUT_BUFFER_TIMEOUT_US);
	atomic_fetch_add_explicit(&decoder->input_attempts, 1, memory_order_relaxed);
	atomic_fetch_add_explicit(&decoder->input_wait_us, chiaki_time_now_monotonic_us() - started, memory_order_relaxed);
	if(index < 0)
		goto done;
	size_t capacity = 0;
	uint8_t *dst = AMediaCodec_getInputBuffer(decoder->codec, (size_t)index, &capacity);
	if(!dst || !capacity)
	{
		decoder->shutdown_output = true;
		goto done;
	}
	uint64_t timestamp = chiaki_time_now_monotonic_us();
	if(timestamp <= decoder->timestamp_cur)
		timestamp = decoder->timestamp_cur + 1;
	decoder->timestamp_cur = timestamp;
	if(buf_size > capacity)
	{
		// Return the unused input slot. Do not submit partial compressed data.
		CHIAKI_LOGW(decoder->log, "Video sample exceeds decoder input capacity (%zu > %zu)", buf_size, capacity);
		if(AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, 0, timestamp, 0) != AMEDIA_OK)
			decoder->shutdown_output = true;
		goto done;
	}
	memcpy(dst, buf, buf_size);
	media_status_t r = AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, buf_size, timestamp, 0);
	if(r != AMEDIA_OK)
	{
		CHIAKI_LOGE(decoder->log, "Video input queue failed: %d", (int)r);
		decoder->shutdown_output = true;
		goto done;
	}
	success = true;
done:
	if(!success)
		atomic_fetch_add_explicit(&decoder->input_drops, 1, memory_order_relaxed);
	chiaki_mutex_unlock(&decoder->codec_mutex);
	return success;
}

static void *android_chiaki_video_decoder_output_thread_func(void *user)
{
	AndroidChiakiVideoDecoder *decoder = user;
	chiaki_mutex_lock(&decoder->codec_mutex);
	AMediaCodec *codec = decoder->codec;
	chiaki_mutex_unlock(&decoder->codec_mutex);
	FramePacer pacer = {0};
	while(codec)
	{
		chiaki_mutex_lock(&decoder->codec_mutex);
		bool shutdown = decoder->shutdown_output;
		chiaki_mutex_unlock(&decoder->codec_mutex);
		if(shutdown)
			break;
		AMediaCodecBufferInfo info;
		ssize_t status = AMediaCodec_dequeueOutputBuffer(codec, &info, OUTPUT_BUFFER_TIMEOUT_US);
		if(status >= 0)
		{
			bool render = info.size > 0 && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG);
			uint64_t ready = chiaki_time_now_monotonic_us();
            FramePacerResult pacing = {0};
            if(render)
                pacing = frame_pacer_next(&pacer, ready, decoder->target_fps);
            // Timestamp is in MONOTONIC nanoseconds, not the frame's
            // presentation timestamp or the arrival time in microseconds.
            media_status_t release = render
                ? AMediaCodec_releaseOutputBufferAtTime(codec, (size_t)status, (int64_t)(pacing.target_us * 1000))
                : AMediaCodec_releaseOutputBuffer(codec, (size_t)status, false);
			if(release != AMEDIA_OK)
			{
				CHIAKI_LOGE(decoder->log, "Video output release failed: %d", (int)release);
				break;
			}
			if(render)
			{
				atomic_fetch_add_explicit(&decoder->pacing_wait_us, pacing.target_us - ready, memory_order_relaxed);
                atomic_fetch_add_explicit(&decoder->ready_interval_error_us, pacing.interval_error_us, memory_order_relaxed);
                atomic_fetch_add_explicit(&decoder->ready_long_gaps, pacing.long_gap, memory_order_relaxed);
                atomic_fetch_add_explicit(&decoder->pacing_resyncs, pacing.resync, memory_order_relaxed);
                if(info.presentationTimeUs > 0 && ready >= (uint64_t)info.presentationTimeUs)
                    atomic_fetch_add_explicit(&decoder->output_delay_us, ready - (uint64_t)info.presentationTimeUs, memory_order_relaxed);
                atomic_fetch_add_explicit(&decoder->output_frames, 1, memory_order_release);
			}
			if(info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM)
				break;
		}
		else if(status != AMEDIACODEC_INFO_TRY_AGAIN_LATER &&
				status != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED &&
				status != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
		{
			CHIAKI_LOGE(decoder->log, "Video decoder output failed: %zd", status);
			break;
		}
	}
	chiaki_mutex_lock(&decoder->codec_mutex);
	decoder->shutdown_output = true;
	chiaki_mutex_unlock(&decoder->codec_mutex);
	return NULL;
}

