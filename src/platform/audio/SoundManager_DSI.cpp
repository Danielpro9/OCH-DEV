#include "net/minecraft/src/SoundManager.h"
#include "platform/Log.h"

#ifdef DSI_PLATFORM

// DSi sound backend.
//
// The DS sound hardware plays 16 channels by itself (the ARM7's sound
// registers, driven through libnds's soundPlaySample()), straight from main
// RAM, in PCM8/PCM16/IMA-ADPCM -- no mixing or decoding on the ARM9 at all.
// What it cannot play is the game's own .ogg (Vorbis) files, so those are
// converted once, on the console, to mono IMA-ADPCM .wav files kept on the SD
// card (dsi/audio/DsiSoundConvert.h has the format and the folder):
//
//   * effects: loaded into a bounded RAM cache and played as one-shot ADPCM
//     samples, with distance volume, a left/right pan from where the player
//     looks, and the game's pitch as the playback rate;
//   * music and jukebox records: one stream on channel 15, read from the SD
//     card a block at a time, decoded to PCM16 into a ~2s looping ring
//     buffer that dsiAudioFrame() keeps ahead of the play position;
//   * a sound with no converted file yet is queued and converted in the
//     background, a small slice per frame, and plays from its next use on.
//     The "Convert Sounds" option (GuiDsiConvertSounds) does all of them at
//     once instead, so nothing has to convert during play.

#include <nds.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dsi/audio/DsiAudio.h"
#include "dsi/audio/DsiSoundConvert.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/SoundPoolEntry.h"
#include "platform/PlatformCompat.h"
#include "platform/audio/AudioAssetFormat.h"
#include "platform/audio/AudioSpatialization.h"

namespace
{
constexpr int kMusicChannel = 15;
// Decoded effects held in RAM; least recently used ones go first (never one
// still playing). Converted effects average ~6KB, so this holds well over a
// hundred of them.
#if defined(DSI_NTR_BUILD)
// Plain DS: 4 MB in all. An evicted effect is read again from the ROM's own
// file system (~6 KB, a few ms through the card).
constexpr std::size_t kSfxCacheBudget = 64 * 1024;
#else
constexpr std::size_t kSfxCacheBudget = 256 * 1024;
#endif
// Background conversion slice per frame while something is queued.
constexpr long long kBackgroundConvertUs = 1500;

unsigned long long nowUs()
{
	return PlatformCompat::getMonotonicMicros();
}

AudioListenerState s_listener;
float s_listenerYaw = 0.0f;
bool s_soundReady = false;

int clampByte(float v, int hi)
{
	const int i = static_cast<int>(v + 0.5f);
	return i < 0 ? 0 : (i > hi ? hi : i);
}

// ---- effects -----------------------------------------------------------

struct CachedSfx
{
	DsiSoundData sound;
	unsigned long long lastUse = 0;
	unsigned long long busyUntil = 0; // still playing on some channel until then
};
std::unordered_map<std::string, CachedSfx> s_sfx;
std::size_t s_sfxBytes = 0;

void evictSfxFor(std::size_t needed)
{
	const unsigned long long now = nowUs();
	while (s_sfxBytes + needed > kSfxCacheBudget && !s_sfx.empty())
	{
		auto victim = s_sfx.end();
		for (auto it = s_sfx.begin(); it != s_sfx.end(); ++it)
			if (it->second.busyUntil <= now && (victim == s_sfx.end() || it->second.lastUse < victim->second.lastUse))
				victim = it;
		if (victim == s_sfx.end())
			return; // everything resident is playing right now
		s_sfxBytes -= victim->second.sound.data.size();
		s_sfx.erase(victim);
	}
}

// ---- background conversion queue -------------------------------------------

std::deque<DsiSoundJob> s_queue;
std::unordered_set<std::string> s_queued;
std::unordered_set<std::string> s_failed;
DsiSoundConverter s_converter;
std::string s_converting;
bool s_batchActive = false;

void queueConversion(const std::string &url, int rate)
{
	if (s_failed.count(url) != 0 || s_queued.count(url) != 0 || dsiSoundCachePath(url).empty())
		return;
	s_queued.insert(url);
	// Effects jump the queue: they are short and are what the player is
	// waiting to hear; a song can take minutes of converting.
	if (rate == DSI_SOUND_RATE_EFFECT)
		s_queue.push_front(DsiSoundJob{url, rate});
	else
		s_queue.push_back(DsiSoundJob{url, rate});
}

void pumpConversion(long long budgetUs)
{
	if (s_batchActive)
		return;
	if (!s_converter.active())
	{
		while (!s_queue.empty())
		{
			const DsiSoundJob job = s_queue.front();
			s_queue.pop_front();
			if (!dsiFindConvertedSound(job.url).empty())
			{
				s_queued.erase(job.url);
				continue;
			}
			if (s_converter.begin(job.url, dsiSoundCachePath(job.url), job.rate))
			{
				s_converting = job.url;
				break;
			}
			MC_LOG_WARN("audio", "cannot convert %s\n", job.url.c_str());
			s_queued.erase(job.url);
			s_failed.insert(job.url);
		}
		if (!s_converter.active())
			return;
	}
	const DsiSoundConverter::Status status = s_converter.step(budgetUs, nowUs);
	if (status == DsiSoundConverter::Status::Running)
		return;
	if (status == DsiSoundConverter::Status::Failed)
	{
		MC_LOG_WARN("audio", "conversion failed: %s\n", s_converting.c_str());
		s_failed.insert(s_converting);
	}
	s_queued.erase(s_converting);
	s_converting.clear();
}

// Loads (or finds) a converted effect; queues the conversion if there is none.
CachedSfx *sfxFor(const std::string &url)
{
	auto it = s_sfx.find(url);
	if (it != s_sfx.end())
		return &it->second;
	const std::string path = dsiFindConvertedSound(url);
	if (path.empty())
	{
		queueConversion(url, DSI_SOUND_RATE_EFFECT);
		return nullptr;
	}
	CachedSfx entry;
	if (!dsiLoadSoundFile(path, entry.sound))
	{
		s_failed.insert(url);
		return nullptr;
	}
	evictSfxFor(entry.sound.data.size());
	// The sound hardware reads main RAM directly: write the data out of the
	// ARM9's data cache before it is ever played.
	DC_FlushRange(entry.sound.data.data(), entry.sound.data.size());
	s_sfxBytes += entry.sound.data.size();
	return &(s_sfx[url] = std::move(entry));
}

void playSfx(const std::string &url, float volume, float pan, float pitch)
{
	if (volume <= 0.0f)
		return;
	CachedSfx *sfx = sfxFor(url);
	if (sfx == nullptr)
		return;
	const DsiSoundData &s = sfx->sound;
	const float rate = static_cast<float>(s.rate) * (pitch > 0.0f ? pitch : 1.0f);
	const int freq = clampByte(rate, 65535);
	if (freq < 1000)
		return;
	const int channel = soundPlaySample(s.data.data(), s.adpcm ? SoundFormat_ADPCM : SoundFormat_16Bit,
		static_cast<u32>(s.data.size()), static_cast<u16>(freq), static_cast<u8>(clampByte(volume * 127.0f, 127)),
		static_cast<u8>(clampByte(pan, 127)), false, 0);
	if (channel < 0)
		return; // all 16 channels busy
	const std::size_t samples = s.adpcm ? (s.data.size() - 4) * 2 : s.data.size() / 2;
	sfx->lastUse = nowUs();
	sfx->busyUntil = sfx->lastUse + static_cast<unsigned long long>(samples) * 1000000ull / static_cast<unsigned>(freq) + 50000ull;
}

// Left/right position of a world source relative to where the player looks.
float panFor(float x, float z)
{
	const float dx = x - s_listener.x;
	const float dz = z - s_listener.z;
	const float len = std::sqrt(dx * dx + dz * dz);
	if (len < 0.5f)
		return 64.0f;
	const float yaw = s_listenerYaw * 0.017453292f;
	// Facing (-sin yaw, cos yaw); the player's right is (-cos yaw, -sin yaw).
	const float right = (dx * -std::cos(yaw) + dz * -std::sin(yaw)) / len;
	return 64.0f + 50.0f * right;
}

// Ticks until the next track. Vanilla waits 10-20 minutes (12000-24000
// ticks); on a DSi a session is shorter and the game often runs under 20
// ticks a second, so a whole session could pass without a track (log
// 55ef4fc6). 5-12.5 minutes here.
static int dsiMusicGapTicks(Random &random)
{
	return random.nextInt(9000) + 6000;
}

// ---- music / record stream --------------------------------------------------

#if defined(DSI_NTR_BUILD)
constexpr int kRingSamples = 16384; // ~1s at 16 kHz, 32KB: the plain DS has ~1.5 MB for everything
#else
constexpr int kRingSamples = 32768; // ~2s at 16 kHz, 64KB
#endif
// How far ahead of the play position the ring is kept full; the rest of the
// ring is what protects the part being played from being overwritten.
constexpr int kRefillLead = kRingSamples - 4096;

enum class StreamKind { None, Music, Record };

struct Stream
{
	StreamKind kind = StreamKind::None;
	std::FILE *file = nullptr;
	long dataEnd = 0;
	int rate = 22050;
	float hwRate = 22050.0f;
	float volume = 1.0f;
	DsiAdpcmDecoder decoder;
	std::vector<std::int16_t> ring;
	std::vector<std::uint8_t> block;
	std::vector<std::int16_t> decoded;
	unsigned long long written = 0; // samples written into the ring, total
	unsigned long long endSample = 0; // written count at end of file (0 = not reached)
	unsigned long long startUs = 0;
	bool playing = false;
};
Stream s_stream;

void stopStream()
{
	if (s_stream.playing)
		soundKill(kMusicChannel);
	if (s_stream.file != nullptr)
		std::fclose(s_stream.file);
	s_stream.file = nullptr;
	s_stream.playing = false;
	s_stream.kind = StreamKind::None;
}

bool streamActive()
{
	return s_stream.kind != StreamKind::None;
}

// Appends one decoded block (or silence after the end) to the ring.
void streamWriteBlock()
{
	int count = 0;
	if (s_stream.file != nullptr && std::ftell(s_stream.file) < s_stream.dataEnd &&
		std::fread(s_stream.block.data(), 1, s_stream.block.size(), s_stream.file) == s_stream.block.size())
	{
		count = dsiDecodeAdpcmBlock(s_stream.decoder, s_stream.block.data(), static_cast<int>(s_stream.block.size()),
			s_stream.decoded.data());
	}
	if (count == 0)
	{
		if (s_stream.endSample == 0)
			s_stream.endSample = s_stream.written;
		count = 2048;
		std::fill(s_stream.decoded.begin(), s_stream.decoded.begin() + count, 0);
	}
	const std::size_t at = static_cast<std::size_t>(s_stream.written % kRingSamples);
	const std::size_t first = std::min<std::size_t>(static_cast<std::size_t>(count), kRingSamples - at);
	std::memcpy(&s_stream.ring[at], s_stream.decoded.data(), first * sizeof(std::int16_t));
	DC_FlushRange(&s_stream.ring[at], first * sizeof(std::int16_t));
	if (first < static_cast<std::size_t>(count))
	{
		std::memcpy(&s_stream.ring[0], s_stream.decoded.data() + first, (count - first) * sizeof(std::int16_t));
		DC_FlushRange(&s_stream.ring[0], (count - first) * sizeof(std::int16_t));
	}
	s_stream.written += static_cast<unsigned long long>(count);
}

unsigned long long streamPlayed()
{
	return static_cast<unsigned long long>(static_cast<float>(nowUs() - s_stream.startUs) * s_stream.hwRate / 1000000.0f);
}

// Starts the ring playing from its position 0, which holds sample 0 of
// s_stream.written's count.
void streamKick()
{
	// The hardware's real rate: its timer counts 16.756991 MHz ticks and
	// libnds programs 0x1000000 / freq of them per sample.
	const unsigned divisor = 0x1000000u / static_cast<unsigned>(s_stream.rate);
	s_stream.hwRate = 16756991.0f / static_cast<float>(divisor);
	soundPlaySampleChannel(kMusicChannel, s_stream.ring.data(), SoundFormat_16Bit,
		static_cast<u32>(kRingSamples * sizeof(std::int16_t)), static_cast<u16>(s_stream.rate),
		static_cast<u8>(clampByte(s_stream.volume * 127.0f, 127)), 64, true, 0);
	s_stream.startUs = nowUs();
	s_stream.playing = true;
}

bool startStream(const std::string &url, float volume, StreamKind kind)
{
	stopStream();
	const std::string path = dsiFindConvertedSound(url);
	if (path.empty())
	{
		queueConversion(url, DSI_SOUND_RATE_MUSIC);
		return false;
	}
	long fileBase = 0, fileSize = 0;
	std::FILE *f = dsiOpenAudioFile(path, &fileBase, &fileSize);
	if (f == nullptr)
		return false;
	std::uint8_t header[512];
	const std::size_t got = std::fread(header, 1, fileSize < static_cast<long>(sizeof(header)) ? static_cast<std::size_t>(fileSize) : sizeof(header), f);
	int blockAlign = 0, rate = 0, format = 0, channels = 0;
	long dataStart = -1, dataEnd = -1;
	for (std::size_t pos = 12; pos + 8 <= got;)
	{
		const unsigned len = header[pos + 4] | (header[pos + 5] << 8) | (header[pos + 6] << 16) |
			(static_cast<unsigned>(header[pos + 7]) << 24);
		if (std::memcmp(header + pos, "fmt ", 4) == 0 && pos + 24 <= got)
		{
			format = header[pos + 8] | (header[pos + 9] << 8);
			channels = header[pos + 10] | (header[pos + 11] << 8);
			rate = header[pos + 12] | (header[pos + 13] << 8) | (header[pos + 14] << 16);
			blockAlign = header[pos + 20] | (header[pos + 21] << 8);
		}
		else if (std::memcmp(header + pos, "data", 4) == 0)
		{
			dataStart = static_cast<long>(pos + 8);
			dataEnd = dataStart + static_cast<long>(len);
			break;
		}
		pos += 8 + len + (len & 1);
	}
	if (format != 0x11 || channels != 1 || rate <= 0 || rate > 48000 || blockAlign < 8 || dataStart < 0)
	{
		std::fclose(f);
		MC_LOG_WARN("audio", "unsupported stream file %s\n", path.c_str());
		return false;
	}
	// dataStart/dataEnd are relative to the file; a pak entry starts at fileBase.
	if (dataEnd > fileSize)
		dataEnd = fileSize;
	std::fseek(f, fileBase + dataStart, SEEK_SET);
	s_stream = Stream();
	s_stream.kind = kind;
	s_stream.file = f;
	s_stream.dataEnd = fileBase + dataEnd;
	s_stream.rate = rate;
	s_stream.volume = volume;
	s_stream.ring.assign(kRingSamples, 0);
	s_stream.block.resize(static_cast<std::size_t>(blockAlign));
	s_stream.decoded.resize(static_cast<std::size_t>(blockAlign) * 2 + 8);
	while (s_stream.written < static_cast<unsigned long long>(kRefillLead))
		streamWriteBlock();
	streamKick();
	return true;
}

void pumpStream()
{
	if (!s_stream.playing)
		return;
	const unsigned long long played = streamPlayed();
	if (s_stream.endSample != 0 && played >= s_stream.endSample)
	{
		stopStream();
		return;
	}
	if (played > s_stream.written)
	{
		// A frame longer than the whole ring: the hardware looped over stale
		// data. Re-seat the ring so its position 0 is the next unplayed
		// sample, refill it and restart, instead of letting stale audio cycle.
		soundKill(kMusicChannel);
		const unsigned long long base = s_stream.written;
		while (s_stream.written - base < static_cast<unsigned long long>(kRefillLead))
			streamWriteBlock();
		std::vector<std::int16_t> rotated(kRingSamples);
		for (int i = 0; i < kRingSamples; ++i)
			rotated[i] = s_stream.ring[static_cast<std::size_t>((base + i) % kRingSamples)];
		s_stream.ring.swap(rotated);
		DC_FlushRange(s_stream.ring.data(), kRingSamples * sizeof(std::int16_t));
		s_stream.written -= base;
		if (s_stream.endSample != 0)
			s_stream.endSample = s_stream.endSample > base ? s_stream.endSample - base : 1;
		streamKick();
		return;
	}
	while (s_stream.written < played + static_cast<unsigned long long>(kRefillLead))
		streamWriteBlock();
}

void ensureSound()
{
	if (s_soundReady)
		return;
	soundEnable();
	s_soundReady = true;
	MC_LOG_INFO("audio", "DSi sound ready; converted sounds go to %s\n",
		dsiSoundCachePath("resources/x.ogg").c_str());
}
} // namespace

void dsiAudioFrame()
{
	if (!s_soundReady)
		return;
	pumpStream();
	if (!s_queue.empty() || s_converter.active())
		pumpConversion(kBackgroundConvertUs);
}

void dsiAudioSetBatchConversionActive(bool active)
{
	s_batchActive = active;
	if (active && s_converter.active())
	{
		// The batch screen redoes this file itself.
		s_converter.abort();
		s_queued.erase(s_converting);
		s_converting.clear();
	}
}

// ---- SoundManager -----------------------------------------------------------

void *SoundManager::sndSystem = nullptr;
bool SoundManager::loaded = false;

namespace
{
SoundManager *s_manager = nullptr;
}

SoundManager::SoundManager()
	: soundPoolSounds(), soundPoolStreaming(), soundPoolMusic(), soundVolume(0),
	  options(nullptr), rand(), ticksBeforeMusic(rand.nextInt(6000) + 1200)
{
	s_manager = this;
}

void SoundManager::tryToSetLibraryAndCodecs()
{
	ensureSound();
	loaded = true;
}

void SoundManager::loadSoundSettings(GameSettings *gamesettings)
{
	soundPoolStreaming.motionX = false;
	options = gamesettings;
	tryToSetLibraryAndCodecs();
}

void SoundManager::onSoundOptionsChanged()
{
	if (!loaded || options == nullptr)
		return;
	if (s_stream.kind == StreamKind::Music)
	{
		if (options->musicVolume <= 0.0f)
			stopStream();
		else
		{
			s_stream.volume = options->musicVolume;
			soundSetVolume(kMusicChannel, static_cast<u8>(clampByte(s_stream.volume * 127.0f, 127)));
		}
	}
}

void SoundManager::closeMinecraft()
{
	stopStream();
	for (int channel = 0; channel < 16; ++channel)
		soundKill(channel);
	s_sfx.clear();
	s_sfxBytes = 0;
	if (s_manager == this)
		s_manager = nullptr;
	loaded = false;
}

// Only the .ogg originals are registered: hand-converted .wav files sitting
// next to them in resources/ are found through dsiFindConvertedSound() and
// must not become extra variants of the same sound.
// A .wav is accepted only from resources_dsi/ (SD card or assets.pak), where it
// IS the sound: ThreadDownloadResources registers those only for sounds that
// have no .ogg in resources/.
namespace
{
bool registrable(const std::string &file)
{
	return audioPathHasExtension(file, ".ogg") ||
		(audioPathHasExtension(file, ".wav") && file.find("resources_dsi/") != std::string::npos);
}
}

void SoundManager::addSound(const jstring &s, const std::string &file)
{
	if (registrable(file))
		soundPoolSounds.addSound(s, file);
}

void SoundManager::addStreaming(const jstring &s, const std::string &file)
{
	if (registrable(file))
		soundPoolStreaming.addSound(s, file);
}

void SoundManager::addMusic(const jstring &s, const std::string &file)
{
	if (registrable(file))
		soundPoolMusic.addSound(s, file);
}

bool SoundManager::playMusicFileNow(const std::string &file)
{
	if (!loaded || options == nullptr || options->musicVolume <= 0.0f || streamActive())
		return false;
	if (!startStream(file, options->musicVolume, StreamKind::Music))
		return false;
	ticksBeforeMusic = dsiMusicGapTicks(rand);
	return true;
}

void SoundManager::playRandomMusicIfReady()
{
	if (!loaded || options == nullptr || options->musicVolume <= 0.0f || streamActive())
		return;
	if (ticksBeforeMusic > 0)
	{
		--ticksBeforeMusic;
		return;
	}
	SoundPoolEntry *entry = soundPoolMusic.getRandomSound();
	ticksBeforeMusic = dsiMusicGapTicks(rand);
	if (entry != nullptr && !startStream(entry->soundUrl, options->musicVolume, StreamKind::Music))
		ticksBeforeMusic = 200; // not converted yet: try again (maybe another track) in 10s
}

void SoundManager::setListenerPosition(EntityLiving *entityliving, float partialTick)
{
	if (entityliving == nullptr)
		return;
	updateAudioListener(s_listener, entityliving, partialTick);
	s_listenerYaw = entityliving->prevRotationYaw + (entityliving->rotationYaw - entityliving->prevRotationYaw) * partialTick;
}

void SoundManager::playStreaming(const jstring &s, float x, float y, float z, float f3, float)
{
	if (!loaded || options == nullptr)
		return;
	if (s.empty())
	{
		if (s_stream.kind == StreamKind::Record)
			stopStream();
		return;
	}
	if (f3 <= 0.0f || options->soundVolume <= 0.0f)
		return;
	const float attenuation = audioStreamingAttenuation(s_listener, x, y, z);
	if (attenuation <= 0.0f)
		return;
	SoundPoolEntry *entry = soundPoolStreaming.getRandomSoundFromSoundPool(s);
	if (entry != nullptr && startStream(entry->soundUrl, 0.5f * attenuation * options->soundVolume, StreamKind::Record))
		ticksBeforeMusic = dsiMusicGapTicks(rand);
}

void SoundManager::playSound(const jstring &s, float x, float y, float z, float volume, float pitch)
{
	if (!loaded || options == nullptr || options->soundVolume <= 0.0f || volume <= 0.0f)
		return;
	SoundPoolEntry *entry = soundPoolSounds.getRandomSoundFromSoundPool(s);
	if (entry == nullptr)
		return;
	const float attenuation = audioSpatialAttenuation(s_listener, x, y, z, volume);
	if (attenuation <= 0.0f)
		return;
	playSfx(entry->soundUrl, std::min(volume, 1.0f) * attenuation * options->soundVolume, panFor(x, z), pitch);
}

void SoundManager::playSoundFX(const jstring &s, float volume, float pitch)
{
	if (!loaded || options == nullptr || options->soundVolume <= 0.0f)
		return;
	SoundPoolEntry *entry = soundPoolSounds.getRandomSoundFromSoundPool(s);
	if (entry != nullptr)
		playSfx(entry->soundUrl, std::min(volume, 1.0f) * 0.25f * options->soundVolume, 64.0f, pitch);
}

void SoundManager::dsiCollectSoundUrls(std::vector<DsiSoundJob> &out) const
{
	for (SoundPoolEntry *e : soundPoolSounds.allSoundPoolEntries)
		out.push_back(DsiSoundJob{e->soundUrl, DSI_SOUND_RATE_EFFECT});
	for (SoundPoolEntry *e : soundPoolMusic.allSoundPoolEntries)
		out.push_back(DsiSoundJob{e->soundUrl, DSI_SOUND_RATE_MUSIC});
	for (SoundPoolEntry *e : soundPoolStreaming.allSoundPoolEntries)
		out.push_back(DsiSoundJob{e->soundUrl, DSI_SOUND_RATE_MUSIC});
}

void dsiAudioListUnconverted(std::vector<DsiSoundJob> &out)
{
	out.clear();
	if (s_manager == nullptr)
		return;
	s_manager->dsiCollectSoundUrls(out);
	out.erase(std::remove_if(out.begin(), out.end(),
		[](const DsiSoundJob &job) { return dsiSoundCachePath(job.url).empty() || !dsiFindConvertedSound(job.url).empty(); }),
		out.end());
}

#endif // DSI_PLATFORM
