#include "LegacyVideoOptions.h"

#include "LegacyGuiButton.h"
#include "LegacyOptionCheckbox.h"
#include "LegacyOptionSlider.h"
#include "LegacyOptionState.h"
#include "LegacyOptionMetrics.h"
#include "net/minecraft/src/EnumOptions.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiButton.h"
#include "net/minecraft/src/Minecraft.h"
#include "platform/PlatformTuning.h"
#include "platform/PlatformConfig.h"
#include "platform/PlatformUserSettings.h"
#include "net/minecraft/src/RenderGlobal.h"
#include "LegacyUnlock60Warning.h"
#include "LegacyVideoMoreOptions.h"
#if PLATFORM_DSI
#include "dsi/DsiEarlyInit.h"
#include "dsi/tuning/DsiWorldTuning.h"
#endif

namespace
{
enum LegacyVideoButtonId
{
    BUTTON_RENDER_DISTANCE = 300,
    BUTTON_GRAPHICS = 301,
    BUTTON_SMOOTH_LIGHTING = 302,
    BUTTON_VIEW_BOBBING = 303,
    BUTTON_CLOUDS = 304,
    BUTTON_FOG = 305,
    BUTTON_BRIGHTNESS = 306,
    BUTTON_DEFLICKER = 307,
    BUTTON_LIGHTING = 308,
    BUTTON_SHADOWS = 309,
    BUTTON_MINIMAP = 310,
    BUTTON_UNLOCK_60 = 311,
    BUTTON_DYNAMIC_LIGHTS = 312,
    BUTTON_SUN_MOON = 313,
    BUTTON_MORE = 314,
    BUTTON_DONE = 399
};

}

LegacyVideoOptions::LegacyVideoOptions(GuiScreen *parent, GameSettings *settingsValue,
    LegacyOptionsBackgroundMode backgroundModeValue)
    : LegacyOptionsScreen(parent, settingsValue, backgroundModeValue), graphicsCheckbox(nullptr), smoothLightingCheckbox(nullptr),
      viewBobbingCheckbox(nullptr), cloudsCheckbox(nullptr), fogCheckbox(nullptr), deflickerCheckbox(nullptr),
      lightingCheckbox(nullptr), shadowsCheckbox(nullptr), minimapCheckbox(nullptr), unlock60Checkbox(nullptr)
{
}

void LegacyVideoOptions::initGui()
{
#if PLATFORM_WII
    const int_t rowCount = 7;
#elif PLATFORM_PS2
    const int_t rowCount = 6;
#else
    const int_t rowCount = 8;
#endif
    legacySetOptionsRowScale(115); // 15% bigger rows on the bottom screen
    configureLegacyLayout(rowCount, true, LegacyOptionsLayoutPreset::Compact);
    legacySetOptionsRowScale(100);
    const int_t x = legacyLayout.contentX;
    const int_t w = legacyLayout.contentWidth;
    const int_t h = legacyLayout.rowHeight;
    int_t row = 0;

#if PLATFORM_DSI && !DSI_VIDEO_BETA_OPTIONS
    // This release (DSI_VIDEO_BETA_OPTIONS 0): Fancy Graphics and Sun/Moon
    // share a row; no Clouds, no More Options (user request).
    graphicsCheckbox = new LegacyOptionCheckbox(BUTTON_GRAPHICS, x, legacyLayout.rowY(row), w / 2 - 2, h,
        "Fancy Graphics", settings->fancyGraphics);
    sunMoonCheckbox = new LegacyOptionCheckbox(BUTTON_SUN_MOON, x + w / 2 + 2, legacyLayout.rowY(row++),
        w - (w / 2 + 2), h, "Sun/Moon", settings->ofSunMoon);
    controlList.push_back(sunMoonCheckbox);
    smoothLightingCheckbox = new LegacyOptionCheckbox(BUTTON_SMOOTH_LIGHTING, x, legacyLayout.rowY(row++), w, h,
        "Smooth Lighting", legacySmoothLightingChecked(settings->ofAoLevel));
#elif PLATFORM_DSI
    // Fancy Graphics and Clouds share a row, Smooth Lighting and Sun/Moon the
    // next (the Shaders option is under More Options).
    graphicsCheckbox = new LegacyOptionCheckbox(BUTTON_GRAPHICS, x, legacyLayout.rowY(row), w / 2 - 2, h,
        "Fancy Graphics", settings->fancyGraphics);
    cloudsCheckbox = new LegacyOptionCheckbox(BUTTON_CLOUDS, x + w / 2 + 2, legacyLayout.rowY(row++),
        w - (w / 2 + 2), h, "Clouds", legacyCloudsChecked(settings->ofClouds));
    controlList.push_back(cloudsCheckbox);
    smoothLightingCheckbox = new LegacyOptionCheckbox(BUTTON_SMOOTH_LIGHTING, x, legacyLayout.rowY(row), w / 2 - 2, h,
        "Smooth Lighting", legacySmoothLightingChecked(settings->ofAoLevel));
    sunMoonCheckbox = new LegacyOptionCheckbox(BUTTON_SUN_MOON, x + w / 2 + 2, legacyLayout.rowY(row++),
        w - (w / 2 + 2), h, "Sun/Moon", settings->ofSunMoon);
    controlList.push_back(sunMoonCheckbox);
#else
    graphicsCheckbox = new LegacyOptionCheckbox(BUTTON_GRAPHICS, x, legacyLayout.rowY(row++), w, h,
        "Fancy Graphics", settings->fancyGraphics);
    smoothLightingCheckbox = new LegacyOptionCheckbox(BUTTON_SMOOTH_LIGHTING, x, legacyLayout.rowY(row++), w, h,
        "Smooth Lighting", legacySmoothLightingChecked(settings->ofAoLevel));
#endif
#if PLATFORM_DSI
    // View Bobbing and Dynamic Lights share a row (dynamic lights: off by
    // default, user request).
    viewBobbingCheckbox = new LegacyOptionCheckbox(BUTTON_VIEW_BOBBING, x, legacyLayout.rowY(row), w / 2 - 2, h,
        "View Bobbing", settings->viewBobbing);
    dynamicLightsCheckbox = new LegacyOptionCheckbox(BUTTON_DYNAMIC_LIGHTS, x + w / 2 + 2, legacyLayout.rowY(row++),
        w - (w / 2 + 2), h, "Dynamic Lights", settings->dynamicLights);
    controlList.push_back(dynamicLightsCheckbox);
#else
    viewBobbingCheckbox = new LegacyOptionCheckbox(BUTTON_VIEW_BOBBING, x, legacyLayout.rowY(row++), w, h,
        "View Bobbing", settings->viewBobbing);
#endif

    controlList.push_back(graphicsCheckbox);
    if (smoothLightingCheckbox != nullptr)
        controlList.push_back(smoothLightingCheckbox);
    controlList.push_back(viewBobbingCheckbox);

#if PLATFORM_DSI
    // Lighting is always on (no option).
    lightingCheckbox = nullptr;
    // Entity Shadows and Unlock 60 FPS share a row (moved here from the F3
    // menu; turning it on shows LegacyUnlock60Warning first). A Java 1.2.5
    // world is always held to 30 FPS.
    // Plain DS too (user request: the option is back on the DS).
    shadowsCheckbox = new LegacyOptionCheckbox(BUTTON_SHADOWS, x, legacyLayout.rowY(row), w / 2 - 2, h,
        "Shadows", dsiGetShadows());
    unlock60Checkbox = new LegacyOptionCheckbox(BUTTON_UNLOCK_60, x + w / 2 + 2, legacyLayout.rowY(row++),
        w - (w / 2 + 2), h, "Unlock 60 FPS", dsiFrameUnlock60Preference() && !dsiJavaTerrain());
    unlock60Checkbox->enabled = dsiJavaTerrain() == 0;
    controlList.push_back(shadowsCheckbox);
    controlList.push_back(unlock60Checkbox);
    // Fog and the bottom-screen minimap share a row, like Lighting/Shadows.
    fogCheckbox = new LegacyOptionCheckbox(BUTTON_FOG, x, legacyLayout.rowY(row), w / 2 - 2, h,
        "Fog", legacyFogChecked(settings->ofFogOff));
    minimapCheckbox = new LegacyOptionCheckbox(BUTTON_MINIMAP, x + w / 2 + 2, legacyLayout.rowY(row++), w - (w / 2 + 2), h,
        "Minimap", dsiGetMinimap());
    controlList.push_back(fogCheckbox);
    controlList.push_back(minimapCheckbox);
#elif !(PLATFORM_PS2 || PLATFORM_WII)
    cloudsCheckbox = new LegacyOptionCheckbox(BUTTON_CLOUDS, x, legacyLayout.rowY(row++), w, h,
        "Render Clouds", legacyCloudsChecked(settings->ofClouds));
    fogCheckbox = new LegacyOptionCheckbox(BUTTON_FOG, x, legacyLayout.rowY(row++), w, h,
        "Fog", legacyFogChecked(settings->ofFogOff));
    controlList.push_back(cloudsCheckbox);
    controlList.push_back(fogCheckbox);
#else
    cloudsCheckbox = nullptr;
    fogCheckbox = nullptr;
#endif

#if PLATFORM_WII
    // The vertical copy filter is what reads as "anti-aliasing" on the Wii:
    // it steadies a 480i picture at the cost of a vertical blur.
    deflickerCheckbox = new LegacyOptionCheckbox(BUTTON_DEFLICKER, x, legacyLayout.rowY(row++), w, h,
        "Deflicker Filter", settings->wiiDeflicker);
    controlList.push_back(deflickerCheckbox);
#else
    deflickerCheckbox = nullptr;
#endif

    controlList.push_back(new LegacyOptionSlider(BUTTON_RENDER_DISTANCE, x, legacyLayout.rowY(row++), w, h,
        settings, EnumOptions::RENDER_DISTANCE_FINE));
    controlList.push_back(new LegacyOptionSlider(BUTTON_BRIGHTNESS, x, legacyLayout.rowY(row++), w, h,
        settings, EnumOptions::BRIGHTNESS));
#if PLATFORM_DSI && DSI_VIDEO_BETA_OPTIONS
    // More Options (the Shaders option, and more to come) and Done share the last row.
    controlList.push_back(new LegacyGuiButton(BUTTON_MORE, x, legacyLayout.rowY(row), w / 2 - 2, h, "More Options"));
    controlList.push_back(new LegacyGuiButton(BUTTON_DONE, x + w / 2 + 2, legacyLayout.rowY(row), w - (w / 2 + 2), h, "Done"));
#else
    controlList.push_back(new LegacyGuiButton(BUTTON_DONE, x, legacyLayout.rowY(row), w, h, "Done"));
#endif
}

void LegacyVideoOptions::syncCheckboxes()
{
    graphicsCheckbox->setChecked(settings->fancyGraphics);
    if (smoothLightingCheckbox != nullptr)
        smoothLightingCheckbox->setChecked(legacySmoothLightingChecked(settings->ofAoLevel));
    viewBobbingCheckbox->setChecked(settings->viewBobbing);
    if (cloudsCheckbox != nullptr)
        cloudsCheckbox->setChecked(legacyCloudsChecked(settings->ofClouds));
    if (fogCheckbox != nullptr)
        fogCheckbox->setChecked(legacyFogChecked(settings->ofFogOff));
    if (deflickerCheckbox != nullptr)
        deflickerCheckbox->setChecked(settings->wiiDeflicker);
#if PLATFORM_DSI
    if (lightingCheckbox != nullptr)
        lightingCheckbox->setChecked(dsiGetLighting());
    if (shadowsCheckbox != nullptr)
        shadowsCheckbox->setChecked(dsiGetShadows());
    if (minimapCheckbox != nullptr)
        minimapCheckbox->setChecked(dsiGetMinimap());
    if (dynamicLightsCheckbox != nullptr)
        dynamicLightsCheckbox->setChecked(settings->dynamicLights);
    if (sunMoonCheckbox != nullptr)
        sunMoonCheckbox->setChecked(settings->ofSunMoon);
    if (unlock60Checkbox != nullptr)
    {
        unlock60Checkbox->setChecked(dsiFrameUnlock60Preference() && !dsiJavaTerrain());
        unlock60Checkbox->enabled = dsiJavaTerrain() == 0;
    }
#endif
}

void LegacyVideoOptions::actionPerformed(GuiButton *button)
{
    if (button == nullptr || !button->enabled)
        return;

    switch (button->id)
    {
    case BUTTON_GRAPHICS:
        settings->setOptionValue(EnumOptions::GRAPHICS, 1);
        syncCheckboxes();
        return;
    case BUTTON_SMOOTH_LIGHTING:
        settings->setOptionFloatValue(EnumOptions::AO_LEVEL,
            legacySmoothLightingToggleValue(settings->ofAoLevel));
        syncCheckboxes();
        return;
    case BUTTON_VIEW_BOBBING:
        settings->setOptionValue(EnumOptions::VIEW_BOBBING, 1);
        syncCheckboxes();
        return;
#if PLATFORM_DSI
    case BUTTON_DYNAMIC_LIGHTS:
        settings->dynamicLights = !settings->dynamicLights;
        settings->saveOptions();
        // The terrain meshes carry a colour per corner only while it is on
        // (the light grades across a merged face): built again.
        if (mc != nullptr && mc->renderGlobal != nullptr)
            mc->renderGlobal->markAllRenderersDirty();
        syncCheckboxes();
        return;
    case BUTTON_SUN_MOON:
        // The sun and the moon (with Shaders: theirs, with the glow and glare).
        settings->ofSunMoon = !settings->ofSunMoon;
        settings->saveOptions();
        syncCheckboxes();
        return;
    case BUTTON_MORE:
        settings->saveOptions();
        if (mc != nullptr)
            mc->displayGuiScreen(new LegacyVideoMoreOptions(this, settings, backgroundMode));
        return;
    case BUTTON_CLOUDS:
        // On or off: "Fast" clouds when on (one flat layer, the only kind drawn here).
        settings->ofClouds = legacyCloudsChecked(settings->ofClouds) ? 3 : 1;
        settings->saveOptions();
        syncCheckboxes();
        return;
#else
    case BUTTON_CLOUDS:
        settings->ofClouds = legacyCloudsToggledValue(settings->ofClouds);
        settings->saveOptions();
        syncCheckboxes();
        return;
#endif
    case BUTTON_FOG:
        settings->ofFogOff = legacyFogToggledOff(settings->ofFogOff);
        settings->saveOptions();
        syncCheckboxes();
        return;
    case BUTTON_DEFLICKER:
        settings->wiiDeflicker = !settings->wiiDeflicker;
        PlatformUserSettings::setDisplayDeflicker(settings->wiiDeflicker);
        settings->saveOptions();
        syncCheckboxes();
        return;
#if PLATFORM_DSI
    case BUTTON_LIGHTING:
        dsiSetLighting(!dsiGetLighting());
        settings->saveOptions();
        // Every section's colours depend on it.
        if (mc != nullptr && mc->renderGlobal != nullptr)
            mc->renderGlobal->markAllRenderersDirty();
        syncCheckboxes();
        return;
    case BUTTON_SHADOWS:
        dsiSetShadows(!dsiGetShadows());
        settings->saveOptions();
        syncCheckboxes();
        return;
    case BUTTON_MINIMAP:
        dsiSetMinimap(!dsiGetMinimap());
        settings->saveOptions();
        syncCheckboxes();
        return;
    case BUTTON_UNLOCK_60:
        if (dsiJavaTerrain())
            return; // Java worlds stay at 30 FPS
        if (dsiFrameUnlock60Preference())
        {
            dsiSetFrameUnlock60(false); // off: no notice
            settings->saveOptions();
            syncCheckboxes();
        }
        else if (mc != nullptr)
            mc->displayGuiScreen(new LegacyUnlock60Warning(this, settings, backgroundMode));
        return;
#endif
    case BUTTON_DONE:
        returnToParent();
        return;
    default:
        return;
    }
}

void LegacyVideoOptions::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawLegacyBackground(partialTick);
    updateLegacyPointerHover(mouseX, mouseY);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}
