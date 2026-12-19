// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "audio-output.h"

#include "circular-buf.hpp"

#include <chiaki/log.h>
#include <chiaki/thread.h>

#include <oboe/Oboe.h>
#include <new>
#include <atomic>
#include <chiaki/time.h>
#include <algorithm>

#define BUFFER_CHUNK_SIZE 1024
// A small jitter reservoir prevents continuously alternating audio and
// silence when packets arrive in bursts. The PCM queue remains bounded.
#define BUFFER_CHUNKS_COUNT 32
#define MAX_BACKLOG_US 120000
#define TARGET_BACKLOG_US 80000
#define RESUME_BACKLOG_US 45000

using AudioBuffer = CircularBuffer<BUFFER_CHUNKS_COUNT, BUFFER_CHUNK_SIZE>;

class AudioOutput;

class AudioOutputCallback: public oboe::AudioStreamCallback
{
private:
	AudioOutput *audio_output;

public:
	AudioOutputCallback(AudioOutput *audio_output) : audio_output(audio_output) {}
	oboe::DataCallbackResult onAudioReady(oboe::AudioStream *stream, void *audioData, int32_t numFrames) override;
	void onErrorBeforeClose(oboe::AudioStream *stream, oboe::Result error) override;
	void onErrorAfterClose(oboe::AudioStream *stream, oboe::Result error) override;
};

struct AudioOutput
{
	ChiakiLog *log;
	oboe::ManagedStream stream;
	AudioOutputCallback stream_callback;
	AudioBuffer buf;
	std::atomic<uint64_t> bytes_written{0}, bytes_read{0};
	std::atomic<uint64_t> underruns{0}, overruns{0}, trimmed_bytes{0}, route_errors{0};
	std::atomic<uint64_t> bytes_per_second{0};
	std::atomic<bool> reopen_requested{false};
	uint32_t channels = 0, rate = 0;
	bool rebuffering = true; // owned by the audio callback while stream is open
	unsigned int reopen_attempts = 0;
	uint64_t next_reopen_us = 0;

	uint64_t bufferedBytes() const
	{
		uint64_t written = bytes_written.load(std::memory_order_acquire);
		uint64_t read = bytes_read.load(std::memory_order_acquire);
		return written > read ? std::min<uint64_t>(written-read, BUFFER_CHUNKS_COUNT * BUFFER_CHUNK_SIZE) : 0;
	}

	AudioOutput() : stream_callback(this) {}
};

extern "C" void *android_chiaki_audio_output_new(ChiakiLog *log)
{
	try
	{
		auto r = new AudioOutput();
		r->log = log;
		return r;
	}
	catch(const std::bad_alloc &)
	{
		CHIAKI_LOGE(log, "Failed to allocate audio output; continuing without sound");
		return nullptr;
	}
}

extern "C" void android_chiaki_audio_output_free(void *audio_output)
{
	if(!audio_output)
		return;
	auto ao = reinterpret_cast<AudioOutput *>(audio_output);
	ao->stream = nullptr;
	delete ao;
}

// Only called on the audio producer (or during initial settings before that
// producer starts). Stop the old stream before resetting the SPSC queues.
static bool open_audio(AudioOutput *ao)
{
	uint32_t channels = ao->channels, rate = ao->rate;
	// The previous decoder worker has joined; close the previous stream first.
	ao->stream = nullptr;
	ao->buf.Flush();
	ao->rebuffering = true;
	ao->bytes_written.store(0);
	ao->bytes_read.store(0);
	ao->bytes_per_second.store((uint64_t)channels * rate * sizeof(int16_t));
	ao->reopen_requested.store(false);

	oboe::AudioStreamBuilder builder;
	builder.setPerformanceMode(oboe::PerformanceMode::LowLatency)
		->setSharingMode(oboe::SharingMode::Exclusive)
		->setFormat(oboe::AudioFormat::I16)
		->setChannelCount(channels)
		->setSampleRate(rate)
		->setCallback(&ao->stream_callback);

	auto result = builder.openManagedStream(ao->stream);
	if(result != oboe::Result::OK || !ao->stream)
	{
		ao->stream = nullptr;
		builder.setSharingMode(oboe::SharingMode::Shared);
		result = builder.openManagedStream(ao->stream);
	}
	if(result != oboe::Result::OK || !ao->stream)
	{
		CHIAKI_LOGE(ao->log, "Failed to open Oboe stream: %s", oboe::convertToText(result));
		ao->stream = nullptr;
		return false;
	}

	result = ao->stream->start();
	if(result != oboe::Result::OK)
	{
		CHIAKI_LOGE(ao->log, "Failed to start Oboe stream: %s", oboe::convertToText(result));
		ao->stream = nullptr;
		return false;
	}
	return true;
}

extern "C" void android_chiaki_audio_output_settings(uint32_t channels, uint32_t rate, void *audio_output)
{
	if(!audio_output || !channels || !rate)
		return;
	auto ao = reinterpret_cast<AudioOutput *>(audio_output);
	ao->channels = channels;
	ao->rate = rate;
	ao->reopen_attempts = 0;
	ao->next_reopen_us = 0;
	if(!open_audio(ao))
	{
		ao->reopen_requested.store(true);
		ao->next_reopen_us = chiaki_time_now_monotonic_us() + 500000;
	}
}

extern "C" void android_chiaki_audio_output_frame(int16_t *buf, size_t samples_count, void *audio_output)
{
	if(!audio_output || !buf || samples_count > SIZE_MAX / sizeof(int16_t))
		return;
	auto ao = reinterpret_cast<AudioOutput *>(audio_output);
	if(ao->reopen_requested.load())
	{
		uint64_t now = chiaki_time_now_monotonic_us();
		if(!ao->next_reopen_us)
		{
			ao->next_reopen_us = now + 500000;
			return; // allow the error callback to finish before replacing its stream
		}
		if(ao->reopen_attempts >= 3 || now < ao->next_reopen_us)
			return;
		ao->reopen_attempts++;
		ao->next_reopen_us = now + 1000000;
		if(!open_audio(ao))
		{
			ao->reopen_requested.store(true);
			return;
		}
		ao->next_reopen_us = 0;
	}
	if(!ao->stream)
		return;

	size_t buf_size = samples_count * sizeof(int16_t);
	size_t pushed = ao->buf.Push(reinterpret_cast<uint8_t *>(buf), buf_size);
	ao->bytes_written.fetch_add(pushed, std::memory_order_release);
	if(pushed < buf_size)
		ao->overruns.fetch_add(1, std::memory_order_relaxed);
}

oboe::DataCallbackResult AudioOutputCallback::onAudioReady(oboe::AudioStream *stream, void *audio_data, int32_t num_frames)
{
	if(stream->getFormat() != oboe::AudioFormat::I16)
	{
		CHIAKI_LOGE(audio_output->log, "Oboe stream has invalid format in callback");
		return oboe::DataCallbackResult::Stop;
	}

	int32_t bytes_per_frame = stream->getBytesPerFrame();
	if(!audio_data || bytes_per_frame <= 0 || num_frames <= 0 ||
			static_cast<size_t>(num_frames) > SIZE_MAX / static_cast<size_t>(bytes_per_frame))
		return oboe::DataCallbackResult::Stop;
	size_t buf_size_requested = static_cast<size_t>(bytes_per_frame) * static_cast<size_t>(num_frames);
	auto buf = reinterpret_cast<uint8_t *>(audio_data);

	// Only the consumer discards old PCM. Keep sample/frame alignment and
	// trim only when backlog is excessive; never grow latency without bound.
	uint64_t bps = audio_output->bytes_per_second.load();
	uint64_t buffered = audio_output->bufferedBytes();
	if(audio_output->rebuffering)
	{
		uint64_t target = std::min<uint64_t>(bps * RESUME_BACKLOG_US / 1000000, BUFFER_CHUNK_SIZE * (BUFFER_CHUNKS_COUNT - 2));
		if(bps && buffered < std::max<uint64_t>(target, buf_size_requested))
		{
			memset(buf, 0, buf_size_requested);
			return oboe::DataCallbackResult::Continue;
		}
		audio_output->rebuffering = false;
	}
	if(bps && buffered * 1000000 > bps * MAX_BACKLOG_US)
	{
		size_t skip = (size_t)(buffered - bps * TARGET_BACKLOG_US / 1000000);
		skip -= skip % (size_t)bytes_per_frame;
		uint8_t discarded[BUFFER_CHUNK_SIZE];
		while(skip)
		{
			size_t chunk = std::min(skip, sizeof(discarded));
			chunk -= chunk % (size_t)bytes_per_frame;
			if(!chunk) break;
			size_t consumed = audio_output->buf.Pop(discarded, chunk);
			audio_output->bytes_read.fetch_add(consumed, std::memory_order_release);
			audio_output->trimmed_bytes.fetch_add(consumed, std::memory_order_relaxed);
			if(consumed < chunk) break;
			skip -= consumed;
		}
	}
	size_t buf_size_delivered = audio_output->buf.Pop(buf, buf_size_requested);
	audio_output->bytes_read.fetch_add(buf_size_delivered, std::memory_order_release);
	//CHIAKI_LOGW(audio_output->log, "Delivered %llu", (unsigned long long)buf_size_delivered);

	if(buf_size_delivered < buf_size_requested)
	{
		audio_output->underruns.fetch_add(1, std::memory_order_relaxed);
		audio_output->rebuffering = true;
		memset(buf + buf_size_delivered, 0, buf_size_requested - buf_size_delivered);
	}

	return oboe::DataCallbackResult::Continue;
}

void AudioOutputCallback::onErrorBeforeClose(oboe::AudioStream *stream, oboe::Result error)
{
	CHIAKI_LOGE(audio_output->log, "Oboe reported error before close: %s", oboe::convertToText(error));
}

void AudioOutputCallback::onErrorAfterClose(oboe::AudioStream *stream, oboe::Result error)
{
	CHIAKI_LOGE(audio_output->log, "Oboe reported error after close: %s", oboe::convertToText(error));
	audio_output->route_errors.fetch_add(1, std::memory_order_relaxed);
	// The decoder producer will perform a bounded reopen; never open/close a
	// stream recursively on its audio/error callback thread.
	audio_output->reopen_requested.store(true, std::memory_order_release);
}


extern "C" void android_chiaki_audio_output_stats(void *audio_output, AndroidChiakiAudioStats *stats)
{
	*stats = {};
	if(!audio_output) return;
	auto ao = reinterpret_cast<AudioOutput *>(audio_output);
	stats->underruns = ao->underruns.load();
	stats->overruns = ao->overruns.load();
	stats->trimmed_bytes = ao->trimmed_bytes.load();
	stats->route_errors = ao->route_errors.load();
	uint64_t bps = ao->bytes_per_second.load();
	stats->buffered_us = bps ? ao->bufferedBytes() * 1000000 / bps : 0;
}
