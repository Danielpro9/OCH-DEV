#pragma once

#include "ModelBase.h"

class ModelRenderer;

// net.minecraft.src.ModelBiped
class ModelBiped : public ModelBase
{
public:
	ModelBiped();
	~ModelBiped() override;
	ModelBiped(float f);
	ModelBiped(float f, float f1);
	// The player: a 64x64 skin sheet (RenderEngine turns old 64x32 skins into
	// one), the left arm and leg with their own texture, and the second layer
	// (jacket, sleeves, pants) as boxes a little larger than the limbs, as
	// Minecraft draws 64x64 skins.
	static ModelBiped *createPlayer();

	void render(float f, float f1, float f2, float f3, float f4, float f5) override;
	void setRotationAngles(float f, float f1, float f2, float f3, float f4, float f5) override;
	void renderEars(float f);
	void renderCloak(float f);

	ModelRenderer *bipedHead;
	ModelRenderer *bipedHeadwear;
	ModelRenderer *bipedBody;
	ModelRenderer *bipedRightArm;
	ModelRenderer *bipedLeftArm;
	ModelRenderer *bipedRightLeg;
	ModelRenderer *bipedLeftLeg;
	ModelRenderer *bipedEars;
	ModelRenderer *bipedCloak;
	int heldItemLeft;
	int heldItemRight;
	bool isSneak;
	bool aimedBow;
};
