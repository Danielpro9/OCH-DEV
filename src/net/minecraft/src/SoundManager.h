#pragma once

#include <string>
#include "java/Type.h"
#include "java/Random.h"
#include "java/String.h"
#include "SoundPool.h"

class GameSettings;
#ifdef DSI_PLATFORM
#include <vector>
struct DsiSoundJob;
#endif
class EntityLiving;

// net.minecraft.src.SoundManager
class SoundManager
{
public:
	SoundManager();

	void loadSoundSettings(GameSettings *gamesettings);
	void onSoundOptionsChanged();
	void closeMinecraft();
	void addSound(const jstring &s, const std::string &file);
	void addStreaming(const jstring &s, const std::string &file);
	void addMusic(const jstring &s, const std::string &file);
	void playRandomMusicIfReady();
	bool playMusicFileNow(const std::string &file);
	void setListenerPosition(EntityLiving *entityliving, float f);
	void playStreaming(const jstring &s, float f, float f1, float f2, float f3, float f4);
	void playSound(const jstring &s, float f, float f1, float f2, float f3, float f4);
	void playSoundFX(const jstring &s, float f, float f1);
#ifdef DSI_PLATFORM
	// Every registered sound URL with the rate it converts at
	// (platform/audio/SoundManager_DSI.cpp, dsi/audio/DsiAudio.h).
	void dsiCollectSoundUrls(std::vector<DsiSoundJob> &out) const;
#endif

private:
	void tryToSetLibraryAndCodecs();

	static void *sndSystem; // SDL2_mixer / OpenAL handle, opaque pointer
	SoundPool soundPoolSounds;
	SoundPool soundPoolStreaming;
	SoundPool soundPoolMusic;
	int_t soundVolume; // soundCounter / nextSoundIndex
	GameSettings *options;
	static bool loaded;
	Random rand;
	int_t ticksBeforeMusic;
};
