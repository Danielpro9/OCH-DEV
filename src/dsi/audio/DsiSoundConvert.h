#pragma once

// DSi sound files: the game's own .ogg sounds converted, on the console, to
// what the DS sound hardware plays directly -- mono IMA-ADPCM -- and kept on
// the SD card so each sound is only ever converted once.
//
// File format (identical to scratchpad/tools/ogg2ds.py, the PC-side converter
// used to hand-make the first set): a standard RIFF/WAVE, format 0x11 (IMA
// ADPCM), mono, 1024-byte blocks. The blocks are one continuous encoder
// stream: each block header repeats the encoder state reached at the end of
// the previous block, so a PC player plays the file normally (one duplicated
// sample every 2041, inaudible) and dsiLoadSoundFile() can drop every header
// after the first to get the single stream the DS hardware decodes: one
// 4-byte header (initial sample, step index) followed by 4-bit samples.
//
// Where they live (dsiSoundCachePath()): sd:/OptiCraft/data/resources_dsi/,
// or resources_dsi/ inside sd:/OptiCraft/assets.pak, mirroring the layout under
// resources/ -- e.g. resources/newsound/step/grass1.ogg -> resources_dsi/
// newsound/step/grass1.wav. A .wav next to the .ogg in resources/ (the
// hand-converted set) is used too. resources_dsi/ alone is enough: its .wav
// files are registered as the sounds themselves (ThreadDownloadResources).

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

// Output sample rate, kept low on request so the converted files stay small
// (4-bit ADPCM: 5.5KB per second of effect, 8KB per second of music):
// effects at 11 kHz, music and records at 16 kHz. Files already converted at
// another rate keep working -- the rate is read from each file.
constexpr int DSI_SOUND_RATE_EFFECT = 11025;
constexpr int DSI_SOUND_RATE_MUSIC = 16000;

// Converted-file path for a sound URL as the resource loader registers it
// (a loose "sd:/.../resources/<rel>.ogg" path or a "pak://resources/<rel>.ogg"
// entry). Empty if the URL has no "resources/" component.
std::string dsiSoundCachePath(const std::string &soundUrl);

// The converted file to play for soundUrl, else empty. For a .ogg url: the
// resources_dsi/ copy in the mounted assets.pak, else the one on the SD card,
// else a .wav next to a loose .ogg. A .wav url (a sound registered straight
// from resources_dsi/, with no .ogg anywhere) is its own converted file.
std::string dsiFindConvertedSound(const std::string &soundUrl);

// A sound file for reading: a loose file, or one entry of the mounted
// assets.pak ("pak://" path) read in place from the archive. The handle is
// positioned at the start of the file; *base is where it starts in that
// handle and *size its length. nullptr if it cannot be opened.
std::FILE *dsiOpenAudioFile(const std::string &path, long *base, long *size);
bool dsiAudioFileExists(const std::string &path);

// A converted file ready for the hardware.
struct DsiSoundData
{
	std::vector<std::uint8_t> data; // ADPCM: header + nibbles; PCM16: samples. Word-padded.
	int rate = 0;
	bool adpcm = true;
};

// Reads a converted .wav (IMA-ADPCM as above, or plain 16-bit mono PCM) into
// hardware-playable form. false on anything it does not understand.
bool dsiLoadSoundFile(const std::string &path, DsiSoundData &out);

// Decodes IMA-ADPCM blocks (the .wav layout above, headers included) to
// 16-bit PCM, continuing from `state` across calls -- the music stream reads
// its file in pieces. Returns the number of samples written.
struct DsiAdpcmDecoder
{
	int predictor = 0;
	int index = 0;
	bool primed = false;
};
int dsiDecodeAdpcmBlock(DsiAdpcmDecoder &state, const std::uint8_t *block, int blockBytes, std::int16_t *out);

// Incremental .ogg -> .wav conversion: begin(), then step() with a time
// budget until it stops returning Running. Written to "<path>.tmp" and
// renamed on success, so an interrupted conversion never leaves a truncated
// file that would later be played.
class DsiSoundConverter
{
public:
	enum class Status { Running, Done, Failed };

	DsiSoundConverter();
	~DsiSoundConverter();
	DsiSoundConverter(const DsiSoundConverter &) = delete;
	DsiSoundConverter &operator=(const DsiSoundConverter &) = delete;

	bool begin(const std::string &soundUrl, const std::string &outPath, int outRate);
	// nowUs: a monotonic microsecond clock (PlatformCompat on the DSi).
	Status step(long long budgetUs, unsigned long long (*nowUs)());
	void abort();
	bool active() const { return impl != nullptr; }
	// 0..1, or -1 when the source length is unknown.
	float progress() const;

private:
	struct Impl;
	Impl *impl;
	bool finish(bool ok);
};
