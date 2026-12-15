#pragma once

#include <vector>
#include "java/Type.h"
#include "ImageBuffer.h"

class BufferedImage;

// net.minecraft.src.ImageBufferDownload
class ImageBufferDownload : public ImageBuffer
{
public:
    // isPlayerSkin: the 64x64 two-layer player sheet (PlayerSkinLayout.h);
    // false (capes): Java 1.2.5's 64x32 processing.
    explicit ImageBufferDownload(bool isPlayerSkin = true);

    BufferedImage *parseUserSkin(BufferedImage *bufferedimage) override;

private:
    void setOpaque(int_t i, int_t j, int_t k, int_t l);
    void clearAlpha(int_t i, int_t j, int_t k, int_t l);
    bool hasTransparentPixel(int_t i, int_t j, int_t k, int_t l);
    BufferedImage *parseLegacy(BufferedImage *bufferedimage);

    std::vector<unsigned char> imageData;
    int_t imageWidth;
    int_t imageHeight;
    bool playerSkin;
};
