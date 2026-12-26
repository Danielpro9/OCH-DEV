#pragma once

#ifdef DSI_PLATFORM

// Text drawn on the top screen by the 2D engine instead of the 3D one: a
// 16-colour tile layer (main BG1, VRAM banks F and G, which nothing else
// maps) over the 3D picture. Every glyph the 3D engine draws is a polygon
// (two with the shadow), and the debug screen's ~350 characters took ~700 of
// the console's 2048 a frame, so terrain went missing behind it (tester).
// Here they cost no polygon at all.
//
// Two pages: a new text is written into the hidden one and shown when done,
// so the visible one is never half written.

class FontRenderer;

// Whether the layer can be used (the main engine runs the 3D mode).
bool dsiTopTextAvailable();

// Starts a new text: everything FontRenderer draws until dsiTopTextEnd()
// goes to the layer (the GUI pixel scale is `scale` screen pixels).
void dsiTopTextBegin(int scale);
// Shows the text written since dsiTopTextBegin().
void dsiTopTextEnd();
// Whether some of the text written since dsiTopTextBegin() was left out
// because the page ran out of tiles.
bool dsiTopTextFull();
// The text stays shown this frame (call every frame it should be visible;
// a frame without the call hides the layer).
void dsiTopTextKeep();
// Whether something already showed the layer this frame (chat, debug screen).
bool dsiTopTextInUse();
// Bumped by every dsiTopTextBegin(): a caller that wrote the layer can tell
// whether its text is still the one on it.
unsigned dsiTopTextWrites();
// Once a frame, after the frame (ClientProfilerBackend_DSI.cpp).
void dsiTopTextAfterFrame();

// One glyph of a run (DsiGlyphSink::glyphRun()).
struct DsiGlyphRunItem
{
	int x;
	int glyph;
};

// FontRenderer's sink while a text is being written (nullptr otherwise).
struct DsiGlyphSink
{
	virtual void glyph(int textureId, int glyph, int x, int y, unsigned int argb) = 0;
	// glyph() for each item in turn, all on row y in one colour: one call for
	// a string's glyphs between colour changes instead of one per glyph.
	virtual void glyphRun(int textureId, int y, unsigned int argb, const DsiGlyphRunItem *items, int count) = 0;
	virtual void fill(int x0, int y0, int x1, int y1, unsigned int argb) = 0;
protected:
	~DsiGlyphSink() = default;
};
DsiGlyphSink *dsiTopTextSink();

// The font's glyph as an 8x8 mask (a byte a row, bit 7 = left), from the font
// texture; dsiFontGlyphMasksDone() frees what was decoded to read it.
const unsigned char *dsiFontGlyphMask(int textureId, int glyph);
void dsiFontGlyphMasksDone();

#endif
