#include "ModelBox.h"
#include "ModelRenderer.h"
#include "Tessellator.h"
#include "Vec3D.h"
#include "platform/PlatformConfig.h"

namespace
{
// The eight corners: bit 0 the high x side, bit 1 high y, bit 2 high z.
constexpr std::uint8_t kCornerSides[8] = {0, 1, 3, 2, 4, 5, 7, 6};

// The corners of each quad, in the order the quad was built in (vertex 0-3
// textured at (u far, v top), (u near, v top), (u near, v bottom),
// (u far, v bottom)). A mirrored box draws each quad's vertices backwards.
constexpr std::uint8_t kQuadCorners[6][4] = {
    {5, 1, 2, 6}, {0, 4, 7, 3}, {5, 4, 0, 1}, {2, 3, 7, 6}, {1, 0, 3, 2}, {4, 5, 6, 7},
};
}

ModelBox::ModelBox(ModelRenderer* renderer, int textureOffsetX, int textureOffsetY,
                   float x, float y, float z, int sizeX, int sizeY, int sizeZ, float scale) :
    posX1(x),
    posY1(y),
    posZ1(z),
    posX2(x + static_cast<float>(sizeX)),
    posY2(y + static_cast<float>(sizeY)),
    posZ2(z + static_cast<float>(sizeZ)),
    boxName()
{
    float x2 = x + static_cast<float>(sizeX);
    float y2 = y + static_cast<float>(sizeY);
    float z2 = z + static_cast<float>(sizeZ);
    x -= scale;
    y -= scale;
    z -= scale;
    x2 += scale;
    y2 += scale;
    z2 += scale;
    mirrored = renderer != nullptr && renderer->mirror;
    if (mirrored)
    {
        const float swap = x2;
        x2 = x;
        x = swap;
    }
    corner[0][0] = x;
    corner[0][1] = x2;
    corner[1][0] = y;
    corner[1][1] = y2;
    corner[2][0] = z;
    corner[2][1] = z2;
    // Quads 0-1 span y and z, 2-3 x and z, 4-5 x and y (kQuadCorners).
    {
        const bool flatX = corner[0][0] == corner[0][1];
        const bool flatY = corner[1][0] == corner[1][1];
        const bool flatZ = corner[2][0] == corner[2][1];
#if PLATFORM_DSI
        flatQuads = static_cast<std::uint8_t>(((flatY || flatZ) ? 0x03u : 0u) | ((flatX || flatZ) ? 0x0Cu : 0u) |
            ((flatX || flatY) ? 0x30u : 0u));
#else
        (void)flatX; (void)flatY; (void)flatZ;
        flatQuads = 0;
#endif
    }

    const float textureWidth = renderer != nullptr ? renderer->textureWidth : 64.0f;
    const float textureHeight = renderer != nullptr ? renderer->textureHeight : 32.0f;
    // Per quad the texture rectangle's corners (i, j) and (k, l): vertices
    // take u = k or i, v = j or l.
    const int rect[6][4] = {
        {textureOffsetX + sizeZ + sizeX, textureOffsetY + sizeZ,
         textureOffsetX + sizeZ + sizeX + sizeZ, textureOffsetY + sizeZ + sizeY},
        {textureOffsetX, textureOffsetY + sizeZ,
         textureOffsetX + sizeZ, textureOffsetY + sizeZ + sizeY},
        {textureOffsetX + sizeZ, textureOffsetY,
         textureOffsetX + sizeZ + sizeX, textureOffsetY + sizeZ},
        {textureOffsetX + sizeZ + sizeX, textureOffsetY + sizeZ,
         textureOffsetX + sizeZ + sizeX + sizeX, textureOffsetY},
        {textureOffsetX + sizeZ, textureOffsetY + sizeZ,
         textureOffsetX + sizeZ + sizeX, textureOffsetY + sizeZ + sizeY},
        {textureOffsetX + sizeZ + sizeX + sizeZ, textureOffsetY + sizeZ,
         textureOffsetX + sizeZ + sizeX + sizeZ + sizeX, textureOffsetY + sizeZ + sizeY},
    };
    for (int q = 0; q < 6; ++q)
    {
        const int i = rect[q][0], j = rect[q][1], k = rect[q][2], l = rect[q][3];
        uv[q][0] = (float)k / textureWidth;
        uv[q][1] = (float)i / textureWidth;
        uv[q][2] = (float)j / textureHeight;
        uv[q][3] = (float)l / textureHeight;

        // The face normal as TexturedQuad worked it out from its first three
        // vertices: Vec3D subtract (other - this), cross product, normalize,
        // in doubles made from the vertices' floats -- by the Vec3D
        // constructor, which turns -0.0 into 0.0 (the vectors in between come
        // from Vec3D's pool and keep their sign).
        double p[3][3];
        for (int m = 0; m < 3; ++m)
        {
            float f[3];
            quadVertex(q, m, f);
            for (int c = 0; c < 3; ++c)
            {
                double d = f[c];
                if (d == -0.0)
                    d = 0.0;
                p[m][c] = d;
            }
        }
        const double ax = p[0][0] - p[1][0];
        const double ay = p[0][1] - p[1][1];
        const double az = p[0][2] - p[1][2];
        const double bx = p[2][0] - p[1][0];
        const double by = p[2][1] - p[1][1];
        const double bz = p[2][2] - p[1][2];
        double n[3];
        Vec3D::normalizeComponents(by * az - bz * ay, bz * ax - bx * az, bx * ay - by * ax, n);
        normal[q][0] = (float)n[0];
        normal[q][1] = (float)n[1];
        normal[q][2] = (float)n[2];
    }
}

void ModelBox::quadVertex(int q, int m, float out[3]) const
{
    const int built = mirrored ? 3 - m : m;
    const int sides = kCornerSides[kQuadCorners[q][built]];
    out[0] = corner[0][sides & 1];
    out[1] = corner[1][(sides >> 1) & 1];
    out[2] = corner[2][(sides >> 2) & 1];
}

void ModelBox::emitQuad(Tessellator* tessellator, int q, float scale) const
{
    tessellator->setNormal(normal[q][0], normal[q][1], normal[q][2]);
    for (int m = 0; m < 4; ++m)
    {
        const int built = mirrored ? 3 - m : m;
        float p[3];
        quadVertex(q, m, p);
        tessellator->addVertexWithUV(p[0] * scale, p[1] * scale, p[2] * scale,
            uv[q][(built == 1 || built == 2) ? 1 : 0], uv[q][built < 2 ? 2 : 3]);
    }
}

void ModelBox::render(Tessellator* tessellator, float scale) const
{
    for (int q = 0; q < 6; ++q)
    {
        if ((flatQuads >> q) & 1u)
            continue;
        tessellator->startDrawingQuads();
        emitQuad(tessellator, q, scale);
        tessellator->draw();
    }
}

void ModelBox::emitInto(Tessellator* tessellator, float scale) const
{
    for (int q = 0; q < 6; ++q)
        if (!((flatQuads >> q) & 1u))
            emitQuad(tessellator, q, scale);
}

ModelBox* ModelBox::setBoxName(const std::string& name)
{
    boxName = name;
    return this;
}
