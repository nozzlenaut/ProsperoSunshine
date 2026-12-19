// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "audio-decoder.h"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <string.h>

#define CODEC_BUFFER_TIMEOUT_US 10000

static void *android_chiaki_audio_decoder_output_thread_func(void *user);
static void android_chiaki_audio_decoder_header(ChiakiAudioHeader *header, void *user);
static void android_chiaki_audio_decoder_frame(uint8_t *buf, size_t buf_size, void *user);

ChiakiErrorCode android_chiaki_audio_decoder_init(AndroidChiakiAudioDecoder *decoder, ChiakiLog *log)
{
	decoder->log = log;
	memset(&decoder->audio_header, 0, sizeof(decoder->audio_header));
	decoder->codec = NULL;
	decoder->timestamp_cur = 0;
	decoder->shutdown_output = true;
	decoder->output_thread_started = false;
	decoder->cb_user = NULL;
	decoder->settings_cb = NULL;
	decoder->frame_cb = NULL;
	ChiakiErrorCode err = chiaki_mutex_init(&decoder->lifecycle_mutex, false);
	if(err != CHIAKI_ERR_SUCCESS)
		return err;
	err = chiaki_mutex_init(&decoder->codec_mutex, false);
	if(err != CHIAKI_ERR_SUCCESS)
		chiaki_mutex_fini(&decoder->lifecycle_mutex);
	return err;
}

// Stop taking input, then join the polling worker before freeing the codec.
static void shutdown_codec(AndroidChiakiAudioDecoder *decoder)
{
	chiaki_mutex_lock(&decoder->codec_mutex);
	AMediaCodec *codec = decoder->codec;
	decoder->codec = NULL;
	decoder->shutdown_output = true;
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
}

void android_chiaki_audio_decoder_fini(AndroidChiakiAudioDecoder *decoder)
{
	chiaki_mutex_lock(&decoder->lifecycle_mutex);
	shutdown_codec(decoder);
	chiaki_mutex_unlock(&decoder->lifecycle_mutex);
	chiaki_mutex_fini(&decoder->codec_mutex);
	chiaki_mutex_fini(&decoder->lifecycle_mutex);
}

void android_chiaki_audio_decoder_get_sink(AndroidChiakiAudioDecoder *decoder, ChiakiAudioSink *sink)
{
	sink->user = decoder;
	sink->header_cb = android_chiaki_audio_decoder_header;
	sink->frame_cb = android_chiaki_audio_decoder_frame;
}

static void *android_chiaki_audio_decoder_output_thread_func(void *user)
{
	AndroidChiakiAudioDecoder *decoder = user;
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
		ssize_t index = AMediaCodec_dequeueOutputBuffer(codec, &info, CODEC_BUFFER_TIMEOUT_US);
		if(index >= 0)
		{
			if(decoder->frame_cb && info.size > 0 && info.offset >= 0)
			{
				size_t capacity = 0;
				uint8_t *buf = AMediaCodec_getOutputBuffer(codec, (size_t)index, &capacity);
				size_t offset = (size_t)info.offset;
				size_t size = (size_t)info.size;
				if(buf && offset <= capacity && size <= capacity - offset &&
						offset % sizeof(int16_t) == 0 && size % sizeof(int16_t) == 0)
					decoder->frame_cb((int16_t *)(buf + offset), size / sizeof(int16_t), decoder->cb_user);
				else
					CHIAKI_LOGW(decoder->log, "Invalid PCM output buffer");
			}
			AMediaCodec_releaseOutputBuffer(codec, (size_t)index, false);
			if(info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM)
				break;
		}
		else if(index != AMEDIACODEC_INFO_TRY_AGAIN_LATER &&
				index != AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED &&
				index != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
		{
			CHIAKI_LOGE(decoder->log, "Audio decoder output failed: %zd", index);
			break;
		}
	}
	chiaki_mutex_lock(&decoder->codec_mutex);
	decoder->shutdown_output = true;
	chiaki_mutex_unlock(&decoder->codec_mutex);
	return NULL;
}

// Must hold codec_mutex. An Opus packet must fit in a single input buffer.
static bool queue_audio_locked(AndroidChiakiAudioDecoder *decoder, const uint8_t *buf, size_t size)
{
	if(!decoder->codec || decoder->shutdown_output || !buf || !size)
		return false;
	ssize_t index = AMediaCodec_dequeueInputBuffer(decoder->codec, CODEC_BUFFER_TIMEOUT_US);
	if(index < 0)
		return false;
	size_t capacity = 0;
	uint8_t *dst = AMediaCodec_getInputBuffer(decoder->codec, (size_t)index, &capacity);
	if(!dst || size > capacity)
	{
		CHIAKI_LOGE(decoder->log, "Invalid audio input buffer");
		decoder->shutdown_output = true;
		return false;
	}
	memcpy(dst, buf, size);
	if(AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, size, decoder->timestamp_cur++, 0) != AMEDIA_OK)
	{
		decoder->shutdown_output = true;
		return false;
	}
	return true;
}

static void android_chiaki_audio_decoder_header(ChiakiAudioHeader *header, void *user)
{
	AndroidChiakiAudioDecoder *decoder = user;
	chiaki_mutex_lock(&decoder->lifecycle_mutex);
	shutdown_codec(decoder);
	if(!header || header->channels == 0 || header->channels > 2 || !header->rate)
		goto done;
	decoder->audio_header = *header;

	const char *mime = "audio/opus";
	AMediaCodec *codec = AMediaCodec_createDecoderByType(mime);
	if(!codec)
		goto done;
	AMediaFormat *format = AMediaFormat_new();
	if(!format)
		goto error_codec;
	AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
	AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_CHANNEL_COUNT, header->channels);
	AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_SAMPLE_RATE, header->rate);
	media_status_t r = AMediaCodec_configure(codec, format, NULL, NULL, 0);
	AMediaFormat_delete(format);
	if(r != AMEDIA_OK || AMediaCodec_start(codec) != AMEDIA_OK)
	{
		CHIAKI_LOGE(decoder->log, "Failed to configure or start audio decoder");
		goto error_codec;
	}

	// Configure the audio sink before any PCM callback can run.
	if(decoder->settings_cb)
		decoder->settings_cb(header->channels, header->rate, decoder->cb_user);
	chiaki_mutex_lock(&decoder->codec_mutex);
	decoder->codec = codec;
	decoder->shutdown_output = false;
	ChiakiErrorCode err = chiaki_thread_create(&decoder->output_thread, android_chiaki_audio_decoder_output_thread_func, decoder);
	if(err == CHIAKI_ERR_SUCCESS)
		decoder->output_thread_started = true;
	chiaki_mutex_unlock(&decoder->codec_mutex);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		shutdown_codec(decoder);
		goto done;
	}

	// Preserve the existing three Opus initialization packets.
	uint8_t opus_id_head[19] = {0};
	memcpy(opus_id_head, "OpusHead", 8);
	opus_id_head[8] = 1;
	opus_id_head[9] = header->channels;
	opus_id_head[10] = 0;
	opus_id_head[11] = 15; // 3840 sample pre-skip
	for(unsigned int i = 0; i < 4; i++)
		opus_id_head[12+i] = (uint8_t)(header->rate >> (8*i));
	uint8_t csd[8] = {0};
	chiaki_mutex_lock(&decoder->codec_mutex);
	bool initialized = queue_audio_locked(decoder, opus_id_head, sizeof(opus_id_head)) &&
		queue_audio_locked(decoder, csd, sizeof(csd)) &&
		queue_audio_locked(decoder, csd, sizeof(csd));
	chiaki_mutex_unlock(&decoder->codec_mutex);
	if(!initialized)
	{
		CHIAKI_LOGE(decoder->log, "Audio decoder initialization packets failed");
		shutdown_codec(decoder);
	}
	goto done;

error_codec:
	AMediaCodec_delete(codec);
done:
	chiaki_mutex_unlock(&decoder->lifecycle_mutex);
}

static void android_chiaki_audio_decoder_frame(uint8_t *buf, size_t buf_size, void *user)
{
	AndroidChiakiAudioDecoder *decoder = user;
	chiaki_mutex_lock(&decoder->codec_mutex);
	if(!queue_audio_locked(decoder, buf, buf_size) && decoder->codec && !decoder->shutdown_output)
		CHIAKI_LOGW(decoder->log, "Failed to queue audio packet");
	chiaki_mutex_unlock(&decoder->codec_mutex);
}
