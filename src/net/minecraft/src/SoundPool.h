#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include <map>
#include <string>
#include "java/Type.h"
#include "java/Random.h"
#include "java/String.h"
#include "SoundPoolEntry.h"

// net.minecraft.src.SoundPool
class SoundPool
{
public:
	SoundPool();
	~SoundPool();

	SoundPoolEntry *addSound(const jstring &s, const std::string &file);
	SoundPoolEntry *getRandomSound();
	SoundPoolEntry *getRandomSoundFromSoundPool(const jstring &s);

	Random rand;
#if defined(DSI_PLATFORM)
	// The DS keeps every sound file of the pak registered for the whole
	// session (~590 with a full resources/ tree). As the Java layout -- an
	// entry object per file holding its name and its 40-character "pak://"
	// path, a map node and a vector per name -- that was ~1,700 blocks of
	// 32-64 bytes (~100 KB) on the plain DS heap before the title screen.
	// Here the strings share one buffer, each directory part once, and a
	// file or a name costs 8 or 12 bytes. Same files, same order per name,
	// same Random calls: the same sound is chosen as before.
	struct PooledFile
	{
		std::uint32_t tail;  // text offset: the path after its last '/'
		std::uint16_t dir;   // dirs[] index: the path up to and with that '/'
		std::uint16_t next;  // the name's next file, kNoFile at its last
	};
	struct PooledName
	{
		std::uint32_t key;   // text offset: "step.grass"
		std::uint16_t first, last, count;
	};
	static constexpr std::uint16_t kNoFile = 0xFFFF;
	std::vector<char> text;               // NUL-terminated keys, directories, tails
	std::vector<std::uint32_t> dirs;      // text offsets of the distinct directories
	std::vector<PooledFile> files;        // registration order (getRandomSound())
	std::vector<PooledName> names;        // sorted by key
	// What the getters return: valid until this pool's next call. The sound
	// manager reads soundUrl at once (playSfx()/startStream() copy it).
	SoundPoolEntry scratch;
	// The vectors double as the scan adds (~7 KB of slack for ~600 files):
	// the first lookup after an addSound() gives it back.
	bool trimmed = true;
	void trim();
	std::uint32_t addText(const char *s, std::size_t n);
	int findName(const char *key) const;  // index in names, or -(insert position) - 1
	SoundPoolEntry *entryFor(std::size_t file);
#else
	std::map<jstring, std::vector<SoundPoolEntry*>> nameToSoundPoolEntriesMapping;
	std::vector<SoundPoolEntry*> allSoundPoolEntries;
#endif
	int_t numberOfSoundPoolEntries;
	bool motionX; // isRemovableDigitsFromName (true for sounds, false for streaming)
};
