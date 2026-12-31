#pragma once

class Minecraft;
class EntityRenderer;

// Shader code is never inlined into the frame and tick paths that call it:
// on the DS it stays in the cartridge until the option is on (code cache),
// and it is compiled for size on the DSi too.
#if defined(__arm__)
#define DSI_SHADER_CODE __attribute__((noinline, optimize("Os")))
#else
#define DSI_SHADER_CODE __attribute__((noinline))
#endif

// Shaders option (Video settings, DS and DSi): DsiShaders.cpp.
//
// The sun and the moon with their glow, and glare (the 3D layer brightened,
// lens spots) when looking at a sun the terrain does not hide. Called where
// the sky would be drawn: the renderer's fog colour is the sky's (the clear
// colour), its far plane distance that of the world's projection.
void dsiShaderSky(Minecraft *mc, const EntityRenderer *renderer, float partialTicks);
// Wind in grass, flowers, saplings and leaves: once a tick while the option
// is on, and once more after it is turned off (puts the tiles back).
void dsiShaderWindTick(Minecraft *mc);
extern bool g_dsiShaderWindOn;
// The 3D layer is brightened by the glare right now: then once a frame, the
// glare goes off if the sky was not drawn since the last call (option off,
// no world, the world not drawn).
extern bool g_dsiShaderGlareOn;
void dsiShaderGlareFrame();
