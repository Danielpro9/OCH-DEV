// See DsiSoundConvert.h.
#include "dsi/audio/DsiSoundConvert.h"

#include <cerrno>
#include <cmath>
#include <cstring>
#include <sys/stat.h>

#ifndef DSI_NTR_BUILD
#include "dsi/audio/tremor/ivorbisfile.h"
#endif

#ifndef DSI_SOUND_STANDALONE_TEST
#include "platform/Resources.h"
#include "platform/storage/AssetPak.h"
#endif

namespace
{
const int kStep[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80,
	88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
	658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
	3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289,
	16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
const int kIndexAdjust[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

constexpr int kBlockBytes = 1024;
constexpr int kNibblesPerBlock = (kBlockBytes - 4) * 2;

void put16(std::uint8_t *p, unsigned v) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; }
void put32(std::uint8_t *p, unsigned v) { put16(p, v & 0xffff); put16(p + 2, v >> 16); }
unsigned get16(const std::uint8_t *p) { return p[0] | (p[1] << 8); }
unsigned get32(const std::uint8_t *p) { return get16(p) | (get16(p + 2) << 16); }

std::string resourcesRoot()
{
#ifdef DSI_SOUND_STANDALONE_TEST
	return "./out";
#else
	return PlatformResources::baseDir() + "/data/resources_dsi";
#endif
}

bool endsWithOgg(const std::string &s)
{
	if (s.size() < 4)
		return false;
	std::string ext = s.substr(s.size() - 4);
	for (char &c : ext)
		c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
	return ext == ".ogg";
}

bool endsWithWav(const std::string &s)
{
	if (s.size() < 4)
		return false;
	std::string ext = s.substr(s.size() - 4);
	for (char &c : ext)
		c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
	return ext == ".wav";
}

bool fileExists(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// "newsound/step/grass1" for "<anything>resources/newsound/step/grass1.ogg"
// (loose path or pak:// entry): the part both the .ogg and its converted .wav
// are keyed by. Empty when the url has no "resources/" component.
std::string soundRelStem(const std::string &soundUrl)
{
	const std::size_t at = soundUrl.rfind("resources/");
	if (at == std::string::npos || !endsWithOgg(soundUrl))
		return std::string();
	return soundUrl.substr(at + 10, soundUrl.size() - (at + 10) - 4);
}

void makeParentDirs(const std::string &path)
{
	for (std::size_t i = 1; i < path.size(); ++i)
	{
		if (path[i] != '/')
			continue;
		if (path[i - 1] == ':') // "sd:/" -- the volume root
			continue;
		const std::string dir = path.substr(0, i);
		mkdir(dir.c_str(), 0777);
	}
}

#ifndef DSI_NTR_BUILD
// Tremor reads through these: a loose file, or one entry of assets.pak read
// in place (pak entries are stored uncompressed -- see VorbisAssetOpen.h).
struct OggSource
{
	std::FILE *file = nullptr;
	long base = 0;
	long size = 0;
	long pos = 0;
};

size_t sourceRead(void *ptr, size_t size, size_t nmemb, void *datasource)
{
	OggSource *src = static_cast<OggSource *>(datasource);
	long want = static_cast<long>(size * nmemb);
	if (want > src->size - src->pos)
		want = src->size - src->pos;
	if (want <= 0 || size == 0)
		return 0;
	if (std::fseek(src->file, src->base + src->pos, SEEK_SET) != 0)
		return 0;
	const size_t got = std::fread(ptr, 1, static_cast<size_t>(want), src->file);
	src->pos += static_cast<long>(got);
	return got / size;
}

int sourceSeek(void *datasource, ogg_int64_t offset, int whence)
{
	OggSource *src = static_cast<OggSource *>(datasource);
	long target = static_cast<long>(offset);
	if (whence == SEEK_CUR)
		target += src->pos;
	else if (whence == SEEK_END)
		target += src->size;
	if (target < 0 || target > src->size)
		return -1;
	src->pos = target;
	return 0;
}

int sourceClose(void *datasource)
{
	OggSource *src = static_cast<OggSource *>(datasource);
	if (src->file != nullptr)
		std::fclose(src->file);
	src->file = nullptr;
	return 0;
}

long sourceTell(void *datasource)
{
	return static_cast<OggSource *>(datasource)->pos;
}

bool openSource(const std::string &url, OggSource &src)
{
#ifndef DSI_SOUND_STANDALONE_TEST
	if (AssetPak::isPakPath(url))
	{
		std::uint32_t offset = 0, size = 0;
		if (!AssetPak::locate(AssetPak::keyOf(url), &offset, &size))
			return false;
		src.file = std::fopen(AssetPak::archivePath().c_str(), "rb");
		src.base = static_cast<long>(offset);
		src.size = static_cast<long>(size);
		return src.file != nullptr;
	}
#endif
	src.file = std::fopen(url.c_str(), "rb");
	if (src.file == nullptr)
		return false;
	std::fseek(src.file, 0, SEEK_END);
	src.size = std::ftell(src.file);
	src.base = 0;
	return src.size > 0;
}

#endif // !DSI_NTR_BUILD

// One IMA-ADPCM nibble for `sample`, advancing predictor/index.
int encodeNibble(int sample, int &predictor, int &index)
{
	int step = kStep[index];
	int diff = sample - predictor;
	int code = 0;
	if (diff < 0)
	{
		code = 8;
		diff = -diff;
	}
	int delta = step >> 3;
	if (diff >= step) { code |= 4; diff -= step; delta += step; }
	step >>= 1;
	if (diff >= step) { code |= 2; diff -= step; delta += step; }
	step >>= 1;
	if (diff >= step) { code |= 1; delta += step; }
	predictor += (code & 8) ? -delta : delta;
	if (predictor > 32767) predictor = 32767;
	if (predictor < -32768) predictor = -32768;
	index += kIndexAdjust[code];
	if (index < 0) index = 0;
	if (index > 88) index = 88;
	return code;
}

int decodeNibble(int code, int &predictor, int &index)
{
	const int step = kStep[index];
	int delta = step >> 3;
	if (code & 4) delta += step;
	if (code & 2) delta += step >> 1;
	if (code & 1) delta += step >> 2;
	predictor += (code & 8) ? -delta : delta;
	if (predictor > 32767) predictor = 32767;
	if (predictor < -32768) predictor = -32768;
	index += kIndexAdjust[code];
	if (index < 0) index = 0;
	if (index > 88) index = 88;
	return predictor;
}
} // namespace

std::string dsiSoundCachePath(const std::string &soundUrl)
{
	const std::string stem = soundRelStem(soundUrl);
	if (stem.empty())
		return std::string();
	return resourcesRoot() + "/" + stem + ".wav";
}

bool dsiAudioFileExists(const std::string &path)
{
#ifndef DSI_SOUND_STANDALONE_TEST
	if (AssetPak::isPakPath(path))
		return AssetPak::exists(AssetPak::keyOf(path));
#endif
	return fileExists(path);
}

std::FILE *dsiOpenAudioFile(const std::string &path, long *base, long *size)
{
	std::FILE *f = nullptr;
	long entryBase = 0, entrySize = 0;
#ifndef DSI_SOUND_STANDALONE_TEST
	if (AssetPak::isPakPath(path))
	{
		std::uint32_t offset = 0, length = 0;
		if (!AssetPak::locate(AssetPak::keyOf(path), &offset, &length))
			return nullptr;
		f = std::fopen(AssetPak::archivePath().c_str(), "rb");
		entryBase = static_cast<long>(offset);
		entrySize = static_cast<long>(length);
	}
	else
#endif
	{
		f = std::fopen(path.c_str(), "rb");
		if (f != nullptr)
		{
			std::fseek(f, 0, SEEK_END);
			entrySize = std::ftell(f);
		}
	}
	if (f == nullptr)
		return nullptr;
	if (std::fseek(f, entryBase, SEEK_SET) != 0)
	{
		std::fclose(f);
		return nullptr;
	}
	if (base != nullptr)
		*base = entryBase;
	if (size != nullptr)
		*size = entrySize;
	return f;
}

std::string dsiFindConvertedSound(const std::string &soundUrl)
{
	// A sound registered straight from resources_dsi/ -- no .ogg anywhere --
	// is its own converted file.
	if (endsWithWav(soundUrl))
		return dsiAudioFileExists(soundUrl) ? soundUrl : std::string();

	const std::string stem = soundRelStem(soundUrl);
	if (!stem.empty())
	{
#ifndef DSI_SOUND_STANDALONE_TEST
		// resources_dsi/ inside assets.pak (or assets.pack) in the OptiCraft folder. The
		// sound code can ask before any texture lookup has mounted it, so mount it here.
		AssetPak::mountFrom(PlatformResources::baseDir());
		if (AssetPak::mounted())
		{
			const std::string key = "resources_dsi/" + stem + ".wav";
			if (AssetPak::exists(key))
				return AssetPak::makePath(key);
		}
#endif
		const std::string cached = resourcesRoot() + "/" + stem + ".wav";
		if (fileExists(cached))
			return cached;
	}
#ifndef DSI_SOUND_STANDALONE_TEST
	if (!AssetPak::isPakPath(soundUrl) && endsWithOgg(soundUrl))
#else
	if (endsWithOgg(soundUrl))
#endif
	{
		std::string sibling = soundUrl;
		sibling.replace(sibling.size() - 4, 4, ".wav");
		if (fileExists(sibling))
			return sibling;
	}
	return std::string();
}

int dsiDecodeAdpcmBlock(DsiAdpcmDecoder &state, const std::uint8_t *block, int blockBytes, std::int16_t *out)
{
	if (blockBytes < 4)
		return 0;
	int written = 0;
	// Every header after the first only repeats the state the previous block
	// ended in (see DsiSoundConvert.h), so it is read once, then skipped.
	if (!state.primed)
	{
		state.predictor = static_cast<std::int16_t>(get16(block));
		state.index = block[2] > 88 ? 88 : block[2];
		state.primed = true;
		out[written++] = static_cast<std::int16_t>(state.predictor);
	}
	for (int i = 4; i < blockBytes; ++i)
	{
		out[written++] = static_cast<std::int16_t>(decodeNibble(block[i] & 15, state.predictor, state.index));
		out[written++] = static_cast<std::int16_t>(decodeNibble(block[i] >> 4, state.predictor, state.index));
	}
	return written;
}

bool dsiLoadSoundFile(const std::string &path, DsiSoundData &out)
{
	long base = 0, size = 0;
	std::FILE *f = dsiOpenAudioFile(path, &base, &size);
	if (f == nullptr)
		return false;
	std::vector<std::uint8_t> file;
	if (size > 12 && size < 8 * 1024 * 1024)
	{
		file.resize(static_cast<std::size_t>(size));
		if (std::fread(file.data(), 1, file.size(), f) != file.size())
			file.clear();
	}
	std::fclose(f);
	if (file.size() < 12 || std::memcmp(file.data(), "RIFF", 4) != 0 || std::memcmp(file.data() + 8, "WAVE", 4) != 0)
		return false;

	unsigned format = 0, channels = 0, rate = 0, blockAlign = 0, bits = 0;
	const std::uint8_t *data = nullptr;
	std::size_t dataBytes = 0;
	for (std::size_t pos = 12; pos + 8 <= file.size();)
	{
		const std::uint8_t *chunk = file.data() + pos;
		const std::size_t len = get32(chunk + 4);
		if (pos + 8 + len > file.size())
			break;
		if (std::memcmp(chunk, "fmt ", 4) == 0 && len >= 16)
		{
			format = get16(chunk + 8);
			channels = get16(chunk + 10);
			rate = get32(chunk + 12);
			blockAlign = get16(chunk + 20);
			bits = get16(chunk + 22);
		}
		else if (std::memcmp(chunk, "data", 4) == 0)
		{
			data = chunk + 8;
			dataBytes = len;
		}
		pos += 8 + len + (len & 1);
	}
	if (data == nullptr || channels != 1 || rate == 0 || rate > 65535)
		return false;

	out.rate = static_cast<int>(rate);
	out.data.clear();
	if (format == 0x11 && blockAlign >= 8)
	{
		// Keep the first block's header, drop every later one.
		out.adpcm = true;
		out.data.reserve(dataBytes + 4);
		for (std::size_t block = 0; block * blockAlign < dataBytes; ++block)
		{
			const std::uint8_t *b = data + block * blockAlign;
			const std::size_t bytes = std::min<std::size_t>(blockAlign, dataBytes - block * blockAlign);
			if (bytes <= 4)
				break;
			if (block == 0)
				out.data.insert(out.data.end(), b, b + bytes);
			else
				out.data.insert(out.data.end(), b + 4, b + bytes);
		}
	}
	else if (format == 1 && bits == 16)
	{
		out.adpcm = false;
		out.data.assign(data, data + (dataBytes & ~static_cast<std::size_t>(1)));
	}
	else
	{
		return false;
	}
	while (out.data.size() & 3) // the hardware counts length in words
		out.data.push_back(0);
	return out.data.size() > 4;
}

#ifndef DSI_NTR_BUILD
struct DsiSoundConverter::Impl
{
	OggSource source;
	OggVorbis_File vf;
	bool vfOpen = false;
	std::FILE *out = nullptr;
	std::string outPath;
	std::string tmpPath;
	int outRate = DSI_SOUND_RATE_EFFECT;
	int inRate = 44100;
	int channels = 1;
	long long totalIn = -1;
	long long decodedIn = 0;
	int bitstream = 0;

	// Resampler: a 31-tap windowed-sinc low-pass (cutoff 0.45 x output rate,
	// Q14 coefficients) evaluated only at the output instants, picked with a
	// 16.16 fixed-point phase. A plain average of the input samples in each
	// output period let the hiss of noisy effects (footsteps, digging) fold
	// back as audible aliasing: 4.5 dB SNR against ffmpeg's resampler on
	// step/grass1 versus ~15 dB with this filter.
	static constexpr int kTaps = 31;
	int taps[kTaps];
	int history[kTaps];
	int historyPos = 0;
	unsigned phaseStep = 0;
	unsigned phase = 0;

	void designFilter()
	{
		const double cutoff = 0.45 * static_cast<double>(outRate) / static_cast<double>(inRate);
		double sum = 0.0;
		double h[kTaps];
		for (int i = 0; i < kTaps; ++i)
		{
			const double m = i - (kTaps - 1) / 2.0;
			const double x = 2.0 * cutoff * m;
			const double sinc = m == 0.0 ? 1.0 : std::sin(3.14159265358979 * x) / (3.14159265358979 * x);
			const double window = 0.54 - 0.46 * std::cos(2.0 * 3.14159265358979 * i / (kTaps - 1));
			h[i] = 2.0 * cutoff * sinc * window;
			sum += h[i];
		}
		for (int i = 0; i < kTaps; ++i)
			taps[i] = static_cast<int>(h[i] / sum * 16384.0 + (h[i] >= 0 ? 0.5 : -0.5));
		std::memset(history, 0, sizeof(history));
	}

	// Encoder: one 1024-byte block at a time, continuous state across blocks.
	bool started = false;
	int predictor = 0;
	int index = 0;
	std::uint8_t block[kBlockBytes];
	int nibbles = 0; // nibbles written into the current block
	unsigned blocks = 0;

	void startBlock()
	{
		std::memset(block, 0, sizeof(block));
		put16(block, static_cast<unsigned>(static_cast<std::uint16_t>(predictor)));
		block[2] = static_cast<std::uint8_t>(index);
		nibbles = 0;
	}

	bool flushBlock()
	{
		if (std::fwrite(block, 1, kBlockBytes, out) != static_cast<size_t>(kBlockBytes))
			return false;
		++blocks;
		startBlock();
		return true;
	}

	bool pushOutputSample(int sample)
	{
		if (!started)
		{
			// The first sample becomes the first header verbatim.
			started = true;
			predictor = sample;
			index = 0;
			startBlock();
			return true;
		}
		const int code = encodeNibble(sample, predictor, index);
		block[4 + (nibbles >> 1)] |= static_cast<std::uint8_t>((nibbles & 1) ? (code << 4) : code);
		if (++nibbles == kNibblesPerBlock)
			return flushBlock();
		return true;
	}

	bool pushInputSample(int mono)
	{
		history[historyPos] = mono;
		historyPos = historyPos + 1 == kTaps ? 0 : historyPos + 1;
		phase += 1u << 16;
		if (phase < phaseStep)
			return true;
		phase -= phaseStep;
		int acc = 0;
		int at = historyPos;
		for (int i = 0; i < kTaps; ++i)
		{
			acc += taps[i] * history[at];
			at = at + 1 == kTaps ? 0 : at + 1;
		}
		int sample = (acc + 8192) >> 14;
		if (sample > 32767) sample = 32767;
		if (sample < -32768) sample = -32768;
		return pushOutputSample(sample);
	}

	bool writeHeader(unsigned dataBytes, unsigned samples)
	{
		std::uint8_t h[60];
		std::memcpy(h, "RIFF", 4);
		put32(h + 4, 52 + dataBytes);
		std::memcpy(h + 8, "WAVEfmt ", 8);
		put32(h + 16, 20);
		put16(h + 20, 0x11);
		put16(h + 22, 1);
		put32(h + 24, static_cast<unsigned>(outRate));
		put32(h + 28, static_cast<unsigned>(outRate) * kBlockBytes / (kNibblesPerBlock + 1));
		put16(h + 32, kBlockBytes);
		put16(h + 34, 4);
		put16(h + 36, 2);
		put16(h + 38, kNibblesPerBlock + 1);
		std::memcpy(h + 40, "fact", 4);
		put32(h + 44, 4);
		put32(h + 48, samples);
		std::memcpy(h + 52, "data", 4);
		put32(h + 56, dataBytes);
		return std::fseek(out, 0, SEEK_SET) == 0 && std::fwrite(h, 1, sizeof(h), out) == sizeof(h);
	}
};

DsiSoundConverter::DsiSoundConverter() : impl(nullptr) {}

DsiSoundConverter::~DsiSoundConverter()
{
	abort();
}

bool DsiSoundConverter::begin(const std::string &soundUrl, const std::string &outPath, int outRate)
{
	abort();
	Impl *s = new Impl();
	if (!openSource(soundUrl, s->source))
	{
		sourceClose(&s->source);
		delete s;
		return false;
	}
	ov_callbacks callbacks;
	callbacks.read_func = sourceRead;
	callbacks.seek_func = sourceSeek;
	callbacks.close_func = sourceClose;
	callbacks.tell_func = sourceTell;
	if (ov_open_callbacks(&s->source, &s->vf, nullptr, 0, callbacks) != 0)
	{
		sourceClose(&s->source);
		delete s;
		return false;
	}
	s->vfOpen = true;
	vorbis_info *info = ov_info(&s->vf, -1);
	if (info == nullptr || info->channels < 1 || info->rate <= 0)
	{
		ov_clear(&s->vf);
		delete s;
		return false;
	}
	s->inRate = static_cast<int>(info->rate);
	s->channels = info->channels;
	s->totalIn = static_cast<long long>(ov_pcm_total(&s->vf, -1));
	s->outRate = outRate;
	s->phaseStep = static_cast<unsigned>((static_cast<unsigned long long>(s->inRate) << 16) / static_cast<unsigned>(outRate));
	s->designFilter();

	s->outPath = outPath;
	s->tmpPath = outPath + ".tmp";
	makeParentDirs(s->tmpPath);
	s->out = std::fopen(s->tmpPath.c_str(), "wb");
	if (s->out == nullptr)
	{
		ov_clear(&s->vf);
		delete s;
		return false;
	}
	// Placeholder header, rewritten with the real sizes at the end.
	if (!s->writeHeader(0, 0))
	{
		std::fclose(s->out);
		std::remove(s->tmpPath.c_str());
		ov_clear(&s->vf);
		delete s;
		return false;
	}
	impl = s;
	return true;
}

DsiSoundConverter::Status DsiSoundConverter::step(long long budgetUs, unsigned long long (*nowUs)())
{
	if (impl == nullptr)
		return Status::Failed;
	const unsigned long long start = nowUs();
	char pcm[4096];
	for (;;)
	{
		const long got = ov_read(&impl->vf, pcm, sizeof(pcm), &impl->bitstream);
		if (got == 0)
			return finish(true) ? Status::Done : Status::Failed;
		if (got < 0)
		{
			if (got == OV_HOLE)
				continue; // a gap in the stream: skip it, as players do
			finish(false);
			return Status::Failed;
		}
		const std::int16_t *samples = reinterpret_cast<const std::int16_t *>(pcm);
		const int frames = static_cast<int>(got / (2 * impl->channels));
		for (int i = 0; i < frames; ++i)
		{
			int mono = samples[i * impl->channels];
			if (impl->channels > 1)
				mono = (mono + samples[i * impl->channels + 1]) / 2;
			if (!impl->pushInputSample(mono))
			{
				finish(false);
				return Status::Failed;
			}
		}
		impl->decodedIn += frames;
		if (static_cast<long long>(nowUs() - start) >= budgetUs)
			return Status::Running;
	}
}

float DsiSoundConverter::progress() const
{
	if (impl == nullptr || impl->totalIn <= 0)
		return -1.0f;
	const float p = static_cast<float>(impl->decodedIn) / static_cast<float>(impl->totalIn);
	return p > 1.0f ? 1.0f : p;
}

bool DsiSoundConverter::finish(bool ok)
{
	Impl *s = impl;
	if (s == nullptr)
		return false;
	impl = nullptr;
	if (ok)
	{
		// Pad the last block with the encoder's own current value (silence
		// relative to where the sound ended) so it is a whole block.
		if (!s->started)
			ok = false;
		while (ok && s->nibbles != 0)
			ok = s->pushOutputSample(s->predictor);
		if (ok && s->blocks == 0)
			ok = s->flushBlock(); // a sound shorter than one block's header
	}
	if (ok)
		ok = s->writeHeader(s->blocks * kBlockBytes, s->blocks * (kNibblesPerBlock + 1));
	if (s->out != nullptr)
		ok = (std::fclose(s->out) == 0) && ok;
	s->out = nullptr;
	if (s->vfOpen)
		ov_clear(&s->vf);
	if (ok)
	{
		std::remove(s->outPath.c_str());
		ok = std::rename(s->tmpPath.c_str(), s->outPath.c_str()) == 0;
	}
	if (!ok)
		std::remove(s->tmpPath.c_str());
	delete s;
	return ok;
}

void DsiSoundConverter::abort()
{
	Impl *s = impl;
	if (s == nullptr)
		return;
	impl = nullptr;
	if (s->out != nullptr)
		std::fclose(s->out);
	if (s->vfOpen)
		ov_clear(&s->vf);
	std::remove(s->tmpPath.c_str());
	delete s;
}
#else
// Plain DS: the sounds are WAVs in the ROM already; no Ogg decoder in the 4 MB.
DsiSoundConverter::DsiSoundConverter() : impl(nullptr) {}
DsiSoundConverter::~DsiSoundConverter() {}
bool DsiSoundConverter::begin(const std::string &, const std::string &, int) { return false; }
DsiSoundConverter::Status DsiSoundConverter::step(long long, unsigned long long (*)()) { return Status::Failed; }
float DsiSoundConverter::progress() const { return -1.0f; }
bool DsiSoundConverter::finish(bool) { return false; }
void DsiSoundConverter::abort() {}
#endif
