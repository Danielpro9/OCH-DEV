// See GuiDsiConvertSounds.h.
#ifdef DSI_PLATFORM

#include "dsi/minecraft/GuiDsiConvertSounds.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include "client/Minecraft.h"
#include "net/minecraft/src/GuiButton.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"

namespace
{
constexpr int_t BUTTON_DONE = 0;
// Converting is all this screen does, so it takes most of each tick (ticks
// run at 20 Hz): the screen still redraws a few times a second.
constexpr long long kSliceUs = 40000;

unsigned long long nowUs()
{
	return PlatformCompat::getMonotonicMicros();
}

std::string shortName(const std::string &url)
{
	const std::size_t at = url.rfind("resources/");
	return at == std::string::npos ? url : url.substr(at + 10);
}
} // namespace

GuiDsiConvertSounds::GuiDsiConvertSounds(GuiScreen *parent)
	: parentScreen(parent), next(0), total(0), converted(0), failed(0), listed(false), doneButton(nullptr)
{
}

GuiDsiConvertSounds::~GuiDsiConvertSounds()
{
	converter.abort();
}

void GuiDsiConvertSounds::initGui()
{
	controlList.clear();
	doneButton = new GuiButton(BUTTON_DONE, width / 2 - 100, height - 40, 200, 20, "Cancel");
	controlList.push_back(doneButton);
	if (!listed)
	{
		listed = true;
		dsiAudioListUnconverted(jobs);
		// Effects first (see the header).
		std::stable_sort(jobs.begin(), jobs.end(), [](const DsiSoundJob &a, const DsiSoundJob &b) {
			return a.rate < b.rate;
		});
		total = static_cast<int>(jobs.size());
		dsiAudioSetBatchConversionActive(true);
		MC_LOG_INFO("audio", "convert sounds: %d to convert\n", total);
	}
}

void GuiDsiConvertSounds::updateScreen()
{
	const unsigned long long start = nowUs();
	while (static_cast<long long>(nowUs() - start) < kSliceUs)
	{
		if (!converter.active())
		{
			if (next >= jobs.size())
				break;
			const DsiSoundJob &job = jobs[next++];
			if (!dsiFindConvertedSound(job.url).empty())
			{
				++converted;
				continue;
			}
			if (!converter.begin(job.url, dsiSoundCachePath(job.url), job.rate))
			{
				++failed;
				MC_LOG_WARN("audio", "convert sounds: cannot open %s\n", job.url.c_str());
				continue;
			}
		}
		const long long left = kSliceUs - static_cast<long long>(nowUs() - start);
		const DsiSoundConverter::Status status = converter.step(left > 1000 ? left : 1000, nowUs);
		if (status == DsiSoundConverter::Status::Done)
			++converted;
		else if (status == DsiSoundConverter::Status::Failed)
		{
			++failed;
			MC_LOG_WARN("audio", "convert sounds: failed %s\n", jobs[next - 1].url.c_str());
		}
	}
	if (doneButton != nullptr && next >= jobs.size() && !converter.active())
		doneButton->displayString = "Done";
}

void GuiDsiConvertSounds::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
	drawDefaultBackground();
	drawCenteredString(fontRenderer, "Convert Sounds", width / 2, 20, 0xffffff);
	char line[96];
	const bool finished = next >= jobs.size() && !converter.active();
	if (total == 0)
	{
		drawCenteredString(fontRenderer, "All sounds are already converted.", width / 2, 60, 0xa0a0a0);
	}
	else
	{
		std::snprintf(line, sizeof(line), "%d / %d done%s", converted + failed, total,
			failed > 0 ? " (some failed, see debug.log)" : "");
		drawCenteredString(fontRenderer, line, width / 2, 50, 0xffffff);
		if (!finished && next > 0)
		{
			const float p = converter.progress();
			std::snprintf(line, sizeof(line), "%s %d%%", shortName(jobs[next - 1].url).c_str(),
				p >= 0.0f ? static_cast<int>(p * 100.0f) : 0);
			drawCenteredString(fontRenderer, line, width / 2, 66, 0xa0a0a0);
		}
		// Progress bar.
		const int_t barW = std::min<int_t>(200, width - 40);
		const int_t barX = width / 2 - barW / 2;
		const int_t filled = total > 0 ? barW * (converted + failed) / total : barW;
		drawRect(barX, 84, barX + barW, 92, 0xff303030);
		drawRect(barX, 84, barX + filled, 92, 0xff40c040);
		drawCenteredString(fontRenderer, finished ? "Finished." : "Music and records take a while each.",
			width / 2, 102, 0xa0a0a0);
	}
	GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}

void GuiDsiConvertSounds::onGuiClosed()
{
	converter.abort();
	dsiAudioSetBatchConversionActive(false);
}

void GuiDsiConvertSounds::leave()
{
	converter.abort();
	dsiAudioSetBatchConversionActive(false);
	mc->displayGuiScreen(parentScreen);
}

void GuiDsiConvertSounds::keyTyped(char_t, int_t key)
{
	if (key == 1) // Escape / B
		leave();
}

void GuiDsiConvertSounds::actionPerformed(GuiButton *button)
{
	if (button != nullptr && button->id == BUTTON_DONE)
		leave();
}

#endif // DSI_PLATFORM
