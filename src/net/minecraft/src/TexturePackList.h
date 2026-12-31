#pragma once

#include <vector>
#include <map>
#include <string>
#include "java/String.h"

class Minecraft;
class TexturePackBase;
class TexturePackDefault;

// net.minecraft.src.TexturePackList
class TexturePackList
{
public:
	TexturePackList(Minecraft *minecraft, const std::string &file);
	~TexturePackList();

	bool setTexturePack(TexturePackBase *texturepackbase);
	void updateAvailableTexturePacks();
	const std::vector<TexturePackBase*> &getAvailableTexturePacks() const;
	TexturePackBase *getSelectedTexturePack() const;
	// The pack the menus show as chosen: on the plain DS (DSI_NTR_BUILD) the
	// one saved for the next start (setTexturePack() only saves it there),
	// elsewhere the one in use.
	bool isChosenTexturePack(const TexturePackBase *texturepackbase) const;
	// The plain DS's "restart the game to apply" line, in the game's language
	// when it has one (English otherwise).
	static const char *restartToApplyText();

private:
	std::vector<TexturePackBase*> availableTexturePacks;
	TexturePackDefault *defaultTexturePack;
	std::map<jstring, TexturePackBase*> soundPool; // texturePackCache
	Minecraft *mc;
	std::string texturePackDir;
	jstring currentTexturePack;
	TexturePackBase *selectedTexturePack;
};
