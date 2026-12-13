/*
** soundemitter.cpp
**
** This file is part of mkxp.
**
** Copyright (C) 2014 - 2021 Amaryllis Kulla <ancurio@mapleshrine.eu>
**
** mkxp is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 2 of the License, or
** (at your option) any later version.
**
** mkxp is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with mkxp.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "soundemitter.h"

#include "sharedstate.h"
#include "filesystem.h"
#include "exception.h"
#include "config.h"
#include "util.h"
#include "debugwriter.h"

#include <SDL_sound.h>
#ifdef __vita__
#include "asset_prefetch.h"
#include <SDL_timer.h>
#endif

#define SE_CACHE_MEM (10*1024*1024) // 10 MB
#ifdef __vita__
/* The Vita OpenAL (deps/openal-vita.c) has a fixed number of buffer slots
 * shared by cached sound effects, the sound effects still playing after
 * eviction and the BGM/BGS/ME streams. Keep the cache well under it. */
#define SE_CACHE_MAX_COUNT 192
/* A sound that left the cache stays in memory while a voice holds it. With
 * many voices that could pile up without limit, so past this the oldest
 * such voices stop first (cache + this + one sound bounds SE memory). */
#define SE_ORPHAN_MEM (16*1024*1024)
#else
#define SE_CACHE_MAX_COUNT 100000
#endif

struct SoundBuffer
{
	/* Uniquely identifies this or equal buffer */
	std::string key;

	AL::Buffer::ID alBuffer;

	/* Link into the buffer cache priority list */
	IntruListLink<SoundBuffer> link;

	/* Buffer byte count */
	uint32_t bytes;

	/* Reference count */
	uint16_t refCount; /* cache + every voice can hold one */

	SoundBuffer()
	    : link(this),
	      refCount(1)

	{
		alBuffer = AL::Buffer::gen();
	}

	static SoundBuffer *ref(SoundBuffer *buffer)
	{
		++buffer->refCount;

		return buffer;
	}

	static void deref(SoundBuffer *buffer)
	{
		if (--buffer->refCount == 0)
			delete buffer;
	}

private:
	~SoundBuffer()
	{
		AL::Buffer::del(alBuffer);
	}
};

/* Before: [a][b][c][d], After (index=1): [a][c][d][b] */
static void
arrayPushBack(std::vector<size_t> &array, size_t size, size_t index)
{
	size_t v = array[index];

	for (size_t t = index; t < size-1; ++t)
		array[t] = array[t+1];

	array[size-1] = v;
}

SoundEmitter::SoundEmitter(const Config &conf)
    : bufferBytes(0),
      srcCount(conf.SE.sourceCount),
      alSrcs(srcCount),
      atchBufs(srcCount),
      srcPrio(srcCount)
{
	for (size_t i = 0; i < srcCount; ++i)
	{
		alSrcs[i] = AL::Source::gen();
		atchBufs[i] = 0;
		srcPrio[i] = i;
	}
}

SoundEmitter::~SoundEmitter()
{
	for (size_t i = 0; i < srcCount; ++i)
	{
		AL::Source::stop(alSrcs[i]);
		AL::Source::del(alSrcs[i]);

		if (atchBufs[i])
			SoundBuffer::deref(atchBufs[i]);
	}

	BufferHash::const_iterator iter;
	for (iter = bufferHash.cbegin(); iter != bufferHash.cend(); ++iter)
		SoundBuffer::deref(iter->second);
}

#ifdef __vita__
static bool seFileExistsFast(FileSystem &fs, const std::string &filename)
{
	if (fs.exists(filename.c_str()))
		return true;
	static const char *const kExts[] = {".ogg", ".wav", ".mp3", ".m4a", ".mid"};
	for (const char *ext : kExts)
		if (fs.exists((filename + ext).c_str()))
			return true;
	return false;
}

SoundBuffer *SoundEmitter::cacheDecoded(const std::string &filename,
                                        uint32_t format, uint8_t channels,
                                        uint32_t rate, const void *pcm, uint32_t bytes)
{
	while (buffers.getSize() >= SE_CACHE_MAX_COUNT && !buffers.isEmpty())
	{
		SoundBuffer *last = buffers.tail();
		bufferHash.remove(last->key);
		buffers.remove(last->link);
		bufferBytes -= last->bytes;
		SoundBuffer::deref(last);
	}

	uint8_t sampleSize = formatSampleSize(format);
	SoundBuffer *buffer = new SoundBuffer;
	buffer->bytes = bytes;
	if (!buffer->alBuffer.al)
	{
		SoundBuffer::deref(buffer);
		return 0;
	}
	AL::Buffer::uploadData(buffer->alBuffer, chooseALFormat(sampleSize, channels),
	                       pcm, buffer->bytes, rate);
	buffer->key = filename;

	uint32_t wouldBeBytes = bufferBytes + buffer->bytes;
	while (wouldBeBytes > SE_CACHE_MEM && !buffers.isEmpty())
	{
		SoundBuffer *last = buffers.tail();
		bufferHash.remove(last->key);
		buffers.remove(last->link);
		wouldBeBytes -= last->bytes;
		SoundBuffer::deref(last);
	}

	bufferHash.insert(filename, buffer);
	buffers.prepend(buffer->link);
	bufferBytes = wouldBeBytes;
	return buffer;
}

void SoundEmitter::pumpAsync()
{
	if (pendingPlays.empty())
		return;
	const Uint32 now = SDL_GetTicks();
	for (size_t idx = 0; idx < pendingPlays.size();)
	{
		PendingPlay &req = pendingPlays[idx];
		SoundBuffer *buffer = bufferHash.value(req.filename, 0);
		bool stillPending = false;
		if (!buffer)
		{
			AssetPrefetch::Sound ready;
			if (AssetPrefetch::tryTakeSound(req.filename, ready, stillPending))
				buffer = cacheDecoded(req.filename, ready.format, ready.channels,
				                      ready.rate, ready.pcm.data(), uint32_t(ready.pcm.size()));
		}
		if (buffer)
		{
			const int vol = req.volume;
			const int pit = req.pitch;
			const bool fresh = (now - req.queuedTick) < 1500;
			pendingPlays.erase(pendingPlays.begin() + idx);
			if (fresh)
				playBuffer(buffer, vol, pit);
			continue;
		}
		if (!stillPending || (now - req.queuedTick) >= 2000)
		{
			pendingPlays.erase(pendingPlays.begin() + idx);
			continue;
		}
		++idx;
	}
}
#endif

void SoundEmitter::play(const std::string &filename,
                        int volume,
                        int pitch)
{
#ifdef __vita__
	pumpAsync();
	SoundBuffer *cached = bufferHash.value(filename, 0);
	if (cached)
	{
		buffers.remove(cached->link);
		buffers.prepend(cached->link);
		playBuffer(cached, volume, pitch);
		return;
	}
	AssetPrefetch::Sound ready;
	bool stillPending = false;
	if (AssetPrefetch::tryTakeSound(filename, ready, stillPending))
	{
		SoundBuffer *buffer = cacheDecoded(filename, ready.format, ready.channels,
		                                   ready.rate, ready.pcm.data(), uint32_t(ready.pcm.size()));
		if (buffer)
			playBuffer(buffer, volume, pitch);
		return;
	}
	if (AssetPrefetch::activeForSound() && seFileExistsFast(shState->fileSystem(), filename))
	{
		if (!stillPending)
			AssetPrefetch::request('S', filename, /*urgent=*/true);
		if (pendingPlays.size() >= 12)
			pendingPlays.erase(pendingPlays.begin());
		pendingPlays.push_back({filename, volume, pitch, SDL_GetTicks()});
		return;
	}
#endif
	SoundBuffer *buffer = allocateBuffer(filename);

	if (!buffer)
		return;

	playBuffer(buffer, volume, pitch);
}

void SoundEmitter::playBuffer(SoundBuffer *buffer,
                              int volume,
                              int pitch)
{
	float _volume = clamp<int>(volume, 0, 100) / 100.0f;
	float _pitch  = clamp<int>(pitch, 50, 150) / 100.0f;

#ifdef __vita__
	/* Release evicted sounds held by stopped voices (inaudible), then stop
	 * the oldest voices playing evicted sounds while those pass SE_ORPHAN_MEM. */
	for (;;)
	{
		uint64_t orphanBytes = 0;
		size_t oldest = srcCount;
		for (size_t p = 0; p < srcCount; ++p)
		{
			size_t s = srcPrio[p];
			SoundBuffer *b = atchBufs[s];
			if (!b || b == buffer || bufferHash.value(b->key, 0) == b)
				continue;
			if (AL::Source::getState(alSrcs[s]) != AL_PLAYING)
			{
				AL::Source::detachBuffer(alSrcs[s]);
				SoundBuffer::deref(b);
				atchBufs[s] = 0;
				continue;
			}
			orphanBytes += b->bytes;
			if (oldest == srcCount)
				oldest = s;
		}
		if (orphanBytes <= SE_ORPHAN_MEM || oldest == srcCount)
			break;
		AL::Source::stop(alSrcs[oldest]);
		AL::Source::detachBuffer(alSrcs[oldest]);
		SoundBuffer::deref(atchBufs[oldest]);
		atchBufs[oldest] = 0;
	}
#endif

	/* Try to find first free source */
	size_t i;
	for (i = 0; i < srcCount; ++i)
		if (AL::Source::getState(alSrcs[srcPrio[i]]) != AL_PLAYING)
			break;

	/* If we didn't find any, try to find the lowest priority source
	 * with the same buffer to overtake */
	if (i == srcCount)
		for (size_t j = 0; j < srcCount; ++j)
			if (atchBufs[srcPrio[j]] == buffer)
				i = j;

	/* If we didn't find any, overtake the one with lowest priority */
	if (i == srcCount)
		i = 0;

	size_t srcIndex = srcPrio[i];

	/* Only detach/reattach if it's actually a different buffer */
	bool switchBuffer = (atchBufs[srcIndex] != buffer);

	/* Push the used source to the back of the priority list */
	arrayPushBack(srcPrio, srcCount, i);

	AL::Source::ID src = alSrcs[srcIndex];
	AL::Source::stop(src);

	if (switchBuffer)
		AL::Source::detachBuffer(src);

	SoundBuffer *old = atchBufs[srcIndex];

	if (old)
		SoundBuffer::deref(old);

	atchBufs[srcIndex] = SoundBuffer::ref(buffer);

	if (switchBuffer)
		AL::Source::attachBuffer(src, buffer->alBuffer);

	AL::Source::setVolume(src, _volume);
	AL::Source::setPitch(src, _pitch);

	AL::Source::play(src);
}

void SoundEmitter::stop()
{
#ifdef __vita__
	pendingPlays.clear();
#endif
	for (size_t i = 0; i < srcCount; i++)
		AL::Source::stop(alSrcs[i]);
}

struct SoundOpenHandler : FileSystem::OpenHandler
{
	SoundBuffer *buffer;

	SoundOpenHandler()
	    : buffer(0)
	{}

	bool tryRead(SDL_RWops &ops, const char *ext)
	{
		Sound_Sample *sample = Sound_NewSample(&ops, ext, 0, STREAM_BUF_SIZE);

		if (!sample)
		{
			SDL_RWclose(&ops);
			return false;
		}

		/* Do all of the decoding in the handler so we don't have
		 * to keep the source ops around */
		uint32_t decBytes = Sound_DecodeAll(sample);
		uint8_t sampleSize = formatSampleSize(sample->actual.format);
		uint32_t sampleCount = decBytes / sampleSize;

		buffer = new SoundBuffer;
		buffer->bytes = sampleSize * sampleCount;

		ALenum alFormat = chooseALFormat(sampleSize, sample->actual.channels);

		AL::Buffer::uploadData(buffer->alBuffer, alFormat, sample->buffer,
							   buffer->bytes, sample->actual.rate);

		Sound_FreeSample(sample);

		return true;
	}
};

SoundBuffer *SoundEmitter::allocateBuffer(const std::string &filename)
{
	SoundBuffer *buffer = bufferHash.value(filename, 0);

	if (buffer)
	{
		/* Buffer still in cache.
		 * Move to front of priority list (new buffers are prepended and
		 * eviction takes the tail, so the front is the most recently used). */
		buffers.remove(buffer->link);
		buffers.prepend(buffer->link);

		return buffer;
	}
	else
	{
		/* Buffer not in cache, needs to be loaded. Free a cache slot first
		 * so the new buffer can get an OpenAL buffer. */
		while (buffers.getSize() >= SE_CACHE_MAX_COUNT && !buffers.isEmpty())
		{
			SoundBuffer *last = buffers.tail();
			bufferHash.remove(last->key);
			buffers.remove(last->link);
			bufferBytes -= last->bytes;
			SoundBuffer::deref(last);
		}

#ifdef __vita__
		/* Decoded on another core from this game's load history. */
		AssetPrefetch::Sound ready;
		if (AssetPrefetch::takeSound(filename, ready))
		{
			uint8_t sampleSize = formatSampleSize(ready.format);
			buffer = new SoundBuffer;
			buffer->bytes = uint32_t(ready.pcm.size());
			AL::Buffer::uploadData(buffer->alBuffer, chooseALFormat(sampleSize, ready.channels),
			                       ready.pcm.data(), buffer->bytes, ready.rate);
		}
		else
		{
			const Uint64 loadBegan = SDL_GetPerformanceCounter();
			AssetPrefetch::ForegroundLoad first;
#endif
		SoundOpenHandler handler;
		shState->fileSystem().openRead(handler, filename.c_str());
		buffer = handler.buffer;
#ifdef __vita__
			if (buffer)
				AssetPrefetch::noteSound(filename, double(SDL_GetPerformanceCounter() - loadBegan) * 1000.0 /
				                                       double(SDL_GetPerformanceFrequency()));
		}
#endif

		if (!buffer)
		{
			char buf[512];
			snprintf(buf, sizeof(buf), "Unable to decode sound: %s: %s",
			         filename.c_str(), Sound_GetError());
			Debug() << buf;

			return 0;
		}

		if (!buffer->alBuffer.al)
		{
			/* No OpenAL buffer slot was free: never cache a silent buffer
			 * (it would stay silent until evicted). */
			static bool logged = false;
			if (!logged)
				Debug() << "Sound effect skipped, no audio buffer free:" << filename;
			logged = true;
			SoundBuffer::deref(buffer);
			return 0;
		}

		buffer->key = filename;
		uint32_t wouldBeBytes = bufferBytes + buffer->bytes;

		/* If memory limit is reached, delete lowest priority buffer
		 * until there is room or no buffers left */
		while (wouldBeBytes > SE_CACHE_MEM && !buffers.isEmpty())
		{
			SoundBuffer *last = buffers.tail();
			bufferHash.remove(last->key);
			buffers.remove(last->link);

			wouldBeBytes -= last->bytes;

			SoundBuffer::deref(last);
		}

		bufferHash.insert(filename, buffer);
		buffers.prepend(buffer->link);

		bufferBytes = wouldBeBytes;

		return buffer;
	}
}
