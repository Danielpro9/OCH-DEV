#pragma once
#ifdef DSI_PLATFORM

#include <string>
#include <vector>

// DSi-side hooks of the sound system (platform/audio/SoundManager_DSI.cpp).

// Once per swap (Display_dsi.cpp): refills the music stream and gives the
// background .ogg conversion queue a small time slice.
void dsiAudioFrame();

// A sound to convert: its URL as registered by the resource loader, and the
// output rate (DSI_SOUND_RATE_EFFECT or DSI_SOUND_RATE_MUSIC).
struct DsiSoundJob
{
	std::string url;
	int rate;
};

// Every registered sound (effects, music, records) that has no converted
// file yet -- the list the "Convert Sounds" screen works through.
void dsiAudioListUnconverted(std::vector<DsiSoundJob> &out);

// While the "Convert Sounds" screen runs it owns all conversion work; the
// background queue pauses so the two never write the same file.
void dsiAudioSetBatchConversionActive(bool active);

#endif // DSI_PLATFORM
