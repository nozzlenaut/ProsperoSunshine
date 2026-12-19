// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "video-decoder.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <android/native_window_jni.h>
#include <string.h>

#define INPUT_BUFFER_TIMEOUT_US 10000
#define OUTPUT_BUFFER_TIMEOUT_US 10000

static void *android_chiaki_video_decoder_output_thread_func(void *user);

ChiakiErrorCode android_chiaki_video_decoder_init(AndroidChiakiVideoDecoder *decoder, ChiakiLog *log, int32_t target_width, int32_t target_height, ChiakiCodec codec)
{
	decoder->log = log;
	decoder->codec = NULL;
	decoder->window = NULL;
	decoder->timestamp_cur = 0;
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

bool android_chiaki_video_decoder_set_surface(AndroidChiakiVideoDecoder *decoder, JNIEnv *env, jobject surface)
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
			ANativeWindow_release(decoder->window);
			decoder->window = window;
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
	AMediaCodec *codec = AMediaCodec_createDecoderByType(mime);
	if(!codec)
		goto error_window;
	AMediaFormat *format = AMediaFormat_new();
	if(!format)
		goto error_codec;
	AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
	AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, decoder->target_width);
	AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, decoder->target_height);
	media_status_t r = AMediaCodec_configure(codec, format, window, NULL, 0);
	AMediaFormat_delete(format);
	if(r != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK)
	{
		CHIAKI_LOGE(decoder->log, "Failed to configure or start video decoder");
		goto error_codec;
	}

	chiaki_mutex_lock(&decoder->codec_mutex);
	decoder->codec = codec;
	decoder->window = window;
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

error_codec:
	AMediaCodec_delete(codec);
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

	while(buf_size > 0)
	{
		ssize_t index = AMediaCodec_dequeueInputBuffer(decoder->codec, INPUT_BUFFER_TIMEOUT_US);
		if(index < 0)
			goto done;
		size_t capacity = 0;
		uint8_t *dst = AMediaCodec_getInputBuffer(decoder->codec, (size_t)index, &capacity);
		if(!dst || !capacity)
		{
			decoder->shutdown_output = true;
			goto done;
		}
		size_t count = buf_size > capacity ? capacity : buf_size;
		memcpy(dst, buf, count);
		media_status_t r = AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, count, decoder->timestamp_cur++, 0);
		if(r != AMEDIA_OK)
		{
			CHIAKI_LOGE(decoder->log, "Video input queue failed: %d", (int)r);
			decoder->shutdown_output = true;
			goto done;
		}
		buf += count;
		buf_size -= count;
	}
	success = true;
done:
	chiaki_mutex_unlock(&decoder->codec_mutex);
	return success;
}

static void *android_chiaki_video_decoder_output_thread_func(void *user)
{
	AndroidChiakiVideoDecoder *decoder = user;
	chiaki_mutex_lock(&decoder->codec_mutex);
	AMediaCodec *codec = decoder->codec;
	chiaki_mutex_unlock(&decoder->codec_mutex);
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
			AMediaCodec_releaseOutputBuffer(codec, (size_t)status, info.size > 0);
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
