#pragma once

#include "CryMMDPlugin.h"

namespace CryMMD
{

//! A set of console variables applied for some shots and restored afterwards.
struct SShotVariant
{
	std::string                                      label;
	std::vector<std::pair<std::string, std::string>> cvars;
};

//! A stock reference object placed next to the character (lighting comparison).
struct SShotReference
{
	std::string geometry = "%ENGINE%/EngineAssets/Objects/primitive_sphere.cgf";
	std::string material;        //!< game path of a .mtl; empty = the geometry's own material
	Vec3        offset = ZERO;   //!< metres, relative to the character's origin
	float       scale = 0.3f;
	Vec3        scale3 = ZERO;     //!< non-uniform scale (box:), used instead of scale when non-zero
	float       yawDeg = 0.0f;
	bool        castShadow = false; //!< box: casts shadows (an occluder for receiver tests)
};

//! A named fixed camera (`cam:` key), usable in `views`, `gbuffer:<mode>@<name>` and `animviews`.
struct SShotCamera
{
	std::string name;
	Vec3        target = ZERO;            //!< entity space, metres
	Vec3        dir = Vec3(0, 1, 0);      //!< from target to camera
	float       dist = 1.0f;              //!< metres
	float       fovDeg = 30.0f;
};

struct SShotParams
{
	std::string              cdf;
	std::string              outDir;                 //!< absolute folder; created if missing
	std::string              prefix = "shot";
	std::vector<std::string> views = { "front", "back", "left", "right", "q34", "face" };
	std::vector<std::string> albedoViews;            //!< views repeated with r_DebugGBuffer 4 (albedo)
	std::vector<std::pair<int, std::string>> gbufferViews; //!< (r_DebugGBuffer mode, view)
	std::vector<std::string> morphs;                 //!< face shots with the driver joint set to 1 (pose path)
	std::vector<std::string> overrideMorphs;         //!< face shots through IVertexAnimation::OverrideFrameWeightByName
	std::string              anim;                   //!< optional animation (name or .caf path), seeked per shot
	std::vector<std::string> animFrames;             //!< shots at these frames of the animation
	std::vector<std::string> animViews = { "front", "left" }; //!< views used for the animation frames
	std::vector<std::string> faceFrames;             //!< face close-ups at these animation frames
	std::vector<std::string> faceViews = { "face" }; //!< views used for the face frames (face, face34, face34r)
	bool                     animAlbedo = false;     //!< repeat every animation / face-frame shot in albedo
	bool                     follow = false;         //!< cameras follow the animated character (Center / Head joints)
	std::vector<SShotVariant> variants;              //!< `views` again under each variant's cvars
	std::vector<SShotReference> references;
	std::vector<SShotCamera> cameras;
	bool                     neutralLight = false;   //!< white sun, no fog, no grading/bloom/GI, no probes (MmdShots.cpp)
	float                    ev = 15.0f;             //!< fixed exposure (EV100) used by neutralLight
	float                    hour = 12.0f;           //!< fixed time of day
	float                    settleSec = 2.0f;       //!< wait per shot (streaming, TAA, exposure)
	bool                     castShadow = false;     //!< shadow:1 - the character casts shadows (ENTITY_SLOT_CAST_SHADOW; off by default)
	float                    distScale = 1.0f;
	bool                     hasAt = false;
	float                    atX = 0.0f;
	float                    atY = 0.0f;
};

std::unique_ptr<CJob> CreateShotsJob(const SShotParams& params);

//! White sun, no fog / grading / bloom / GI / probes, fixed exposure ev (EV100); cvars changed are appended to
//! restore (MmdShots.cpp has the full list and the reasons).
void ApplyNeutralLightingState(float ev, std::vector<std::pair<std::string, std::string>>& restore);
//! Sets the cvars back, last change first, and clears the list.
void RestoreCVars(std::vector<std::pair<std::string, std::string>>& restore);

} // namespace CryMMD
