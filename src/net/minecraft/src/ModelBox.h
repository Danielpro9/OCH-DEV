#pragma once

#include <cstdint>
#include <string>

class ModelRenderer;
class Tessellator;

// One box of an entity model: six textured quads. Only what the quads are made
// from is kept -- the box's two corners, each quad's texture rectangle and its
// normal -- and the vertices are formed again whenever the box is drawn or
// captured (ModelRenderer::compileDisplayList()). It used to keep them as an
// object graph (8 corner vertices with a Vec3D each, 24 quad vertices, six
// TexturedQuads and their arrays): ~1.7 KB of small heap blocks a box, ~250 KB
// for the ~150 boxes of the entity models the game builds at start-up.
// emitInto() gives the tessellator exactly the numbers it gave before.
class ModelBox
{
public:
    ModelBox(ModelRenderer* renderer, int textureOffsetX, int textureOffsetY,
             float x, float y, float z, int sizeX, int sizeY, int sizeZ, float scale);

    void render(Tessellator* tessellator, float scale) const;
    void emitInto(Tessellator* tessellator, float scale) const;
    ModelBox* setBoxName(const std::string& name);
    // Vertex m (0-3) of quad q (0-5), unscaled.
    void quadVertex(int q, int m, float out[3]) const;

    const float posX1;
    const float posY1;
    const float posZ1;
    const float posX2;
    const float posY2;
    const float posZ2;
    std::string boxName;

private:
    void emitQuad(Tessellator* tessellator, int q, float scale) const;

    float corner[3][2];   // per axis: the low and the high side (grown by scale; x swapped when mirrored)
    float uv[6][4];       // per quad: u at its far and near edge, v at its top and bottom
    float normal[6][3];
    bool mirrored;
    // Bit q: quad q has no area (a flat box's four edge quads, e.g. the
    // dragon's wing membranes): nothing to see, so the DS build leaves it
    // out of the meshes (16 polygons and 64 vertices a dragon frame).
    std::uint8_t flatQuads;
};
