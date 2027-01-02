// CryMMD runtime plugin - the "MMD Toon Light" entity component.
//
// Lights that only affect MmdShade characters and never add colour: they change the 0..1 light value that drives MmdShade's
// ramp (lit texel -> statistical shade colour); the colour stays with the shade rule.
//   Key (one active): the direction of the terminator (N.L and Face Light Flatten) - the sun, the entity's own rotation, or
//     the entity's rotation in the camera-yaw frame - and global colour settings that take the place of the mmd_ cvars
//     (a cvar set by the user still wins). Cast and self shadows keep the real sun's maps.
//   Point modifier (up to 4, nearest to the camera): Fill pushes the light value toward lit, Cut toward shade, before the
//     threshold / ramp; no shadows. Soften widens the toon transition inside the influence (the terminator stays).
//   Area modifier (points and areas together up to 4): the same actions from a rectangle (distance to it, wrapped N.L
//     toward its closest point) - a broad soft fill for faces.
//   Back light (one active; the data holds two): a rim on the silhouette side facing it, of constant pixel width, found
//     from the scene depth; the one exception to "no colour": the rim is a lifted version of the colour under it (or a custom
//     colour), drawn after the lit / shade decision and not blocked by shadows.
// Every frame (plugin UpdateBeforeRender, also in edit mode) the enabled, visible components are gathered and handed to the
// renderer (IRenderer::SetMmdToonLights -> ForwardShading.cfi cbMmdToonLight); all MmdShade characters get the same lights.
#pragma once

#include <CryEntitySystem/IEntityComponent.h>
#include <CryEntitySystem/IEntity.h>
#include <CrySchematyc/MathTypes.h>
#include <CrySchematyc/Reflection/TypeDesc.h>

#include <vector>

namespace CryMMD
{

enum class EMmdToonLightType
{
	Key,
	Point,
	Area,
	Back,
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdToonLightType>& desc)
{
	desc.SetGUID("{A64DA2D1-BD66-4120-BCD8-810D1F124DED}"_cry_guid);
	desc.SetLabel("Toon Light Type");
	desc.SetDescription("Key: direction of the terminator and global colour settings (one active). Point / Area: a fill / cut / soften "
		"modifier of the light value. Back: a rim light on the silhouette (one active)");
	desc.SetDefaultValue(EMmdToonLightType::Point);
	desc.AddConstant(EMmdToonLightType::Key, "Key", "Key");
	desc.AddConstant(EMmdToonLightType::Point, "Point", "Point");
	desc.AddConstant(EMmdToonLightType::Area, "Area", "Area");
	desc.AddConstant(EMmdToonLightType::Back, "Back", "Back");
}

enum class EMmdToonKeySource
{
	Sun,
	OwnRotation,
	FollowCamera,
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdToonKeySource>& desc)
{
	desc.SetGUID("{5A951449-72AA-4435-932E-E4E8EDF24EA4}"_cry_guid);
	desc.SetLabel("Direction Source");
	desc.SetDescription("Where the key's direction comes from");
	desc.SetDefaultValue(EMmdToonKeySource::Sun);
	desc.AddConstant(EMmdToonKeySource::Sun, "Sun", "Sun");
	desc.AddConstant(EMmdToonKeySource::OwnRotation, "OwnRotation", "Own Rotation");
	desc.AddConstant(EMmdToonKeySource::FollowCamera, "FollowCamera", "Follow Camera");
}

enum class EMmdToonAction
{
	Fill,
	Cut,
	Soften,
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdToonAction>& desc)
{
	desc.SetGUID("{A918F450-A8FE-4792-936C-B963858576E0}"_cry_guid);
	desc.SetLabel("Action");
	desc.SetDescription("Fill: toward lit (opens shade and shadows). Cut: toward shade (carves shade into lit surfaces). Soften: a wider "
		"transition between lit and shade (the terminator stays where it is)");
	desc.SetDefaultValue(EMmdToonAction::Fill);
	desc.AddConstant(EMmdToonAction::Fill, "Fill", "Fill");
	desc.AddConstant(EMmdToonAction::Cut, "Cut", "Cut");
	desc.AddConstant(EMmdToonAction::Soften, "Soften", "Soften");
}

enum class EMmdToonBackSource
{
	OppositeKey,
	OwnRotation,
	FollowCamera,
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdToonBackSource>& desc)
{
	desc.SetGUID("{C3B1E5B0-4F0E-4B8F-9D0A-6E2F7A9C1D41}"_cry_guid);
	desc.SetLabel("Back Direction Source");
	desc.SetDescription("Where the back light's direction comes from");
	desc.SetDefaultValue(EMmdToonBackSource::OppositeKey);
	desc.AddConstant(EMmdToonBackSource::OppositeKey, "OppositeKey", "Opposite Key");
	desc.AddConstant(EMmdToonBackSource::OwnRotation, "OwnRotation", "Own Rotation");
	desc.AddConstant(EMmdToonBackSource::FollowCamera, "FollowCamera", "Follow Camera");
}

enum class EMmdToonRimColour
{
	Rule,
	Custom,
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdToonRimColour>& desc)
{
	desc.SetGUID("{8E0D7C52-2A61-4F3B-B0C4-5D9E1A7F3B62}"_cry_guid);
	desc.SetLabel("Colour Mode");
	desc.SetDescription("Rule: the colour under the rim lifted (lighter, less saturated). Custom: blend toward the Colour below");
	desc.SetDefaultValue(EMmdToonRimColour::Rule);
	desc.AddConstant(EMmdToonRimColour::Rule, "Rule", "Rule");
	desc.AddConstant(EMmdToonRimColour::Custom, "Custom", "Custom");
}

enum class EMmdToonShadeMode
{
	Toon,
	Natural,
};

inline void ReflectType(Schematyc::CTypeDesc<EMmdToonShadeMode>& desc)
{
	desc.SetGUID("{32757FE3-E248-4EBC-86B4-979DC4711BF1}"_cry_guid);
	desc.SetLabel("Shade Mode");
	desc.SetDescription("Toon: two-tone terminator. Natural: smooth gradient through the shade colour ramp");
	desc.SetDefaultValue(EMmdToonShadeMode::Toon);
	desc.AddConstant(EMmdToonShadeMode::Toon, "Toon", "Toon");
	desc.AddConstant(EMmdToonShadeMode::Natural, "Natural", "Natural");
}

//! Key settings (used when Type = Key).
struct SMmdToonKeyParams
{
	inline bool operator==(const SMmdToonKeyParams& r) const
	{
		return source == r.source && bShadeStrength == r.bShadeStrength && (float)shadeStrength == (float)r.shadeStrength &&
		       bStatDepth == r.bStatDepth && (float)statDepth == (float)r.statDepth && bStatSaturation == r.bStatSaturation &&
		       (float)statSaturation == (float)r.statSaturation && bStatHue == r.bStatHue && (float)statHue == (float)r.statHue &&
		       bShadeMode == r.bShadeMode && shadeMode == r.shadeMode;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdToonKeyParams>& desc)
	{
		desc.SetGUID("{059FE968-5643-4CE3-9148-AFD92E30925F}"_cry_guid);
		desc.SetLabel("Key");
		desc.AddMember(&SMmdToonKeyParams::source, 'ksrc', "DirectionSource", "Direction Source",
			"Direction of the terminator on MmdShade characters (N.L and Face Light Flatten). Sun: the level's sun (the same picture as no key "
			"light). Own Rotation: the entity's forward axis is the direction the light travels (the helper arrow). Follow Camera: the "
			"entity's rotation read as if the camera's horizontal heading were world forward - identity rotation = light from the camera; "
			"turn the entity to set the angle the light keeps while the camera moves (replaces the material's Light Follow Camera, which "
			"still works when no key or a Sun key is active). Cast and self shadows always come from the real sun's shadow maps.",
			EMmdToonKeySource::Sun);
		desc.AddMember(&SMmdToonKeyParams::bShadeStrength, 'kosk', "OverrideShadeStrength", "Override Shade Strength",
			"On: Shade Strength below replaces every MmdShade material's value (the console cvar mmd_ShadeStrength still wins when set).", false);
		desc.AddMember(&SMmdToonKeyParams::shadeStrength, 'kshk', "ShadeStrength", "Shade Strength",
			"K: 0 = plain darkening, 1 = the measured shade colour rule, above 1 = its hue / chroma shift exaggerated.", 1.8f);
		desc.AddMember(&SMmdToonKeyParams::bStatDepth, 'kosd', "OverrideStatDepth", "Override Stat Depth",
			"On: Stat Depth below replaces every material's value (mmd_StatDepth still wins when set).", false);
		desc.AddMember(&SMmdToonKeyParams::statDepth, 'kstd', "StatDepth", "Stat Depth",
			"Shade lightness in the measured spread of painted shades: 0 = the rule, +1 = the darker 10 percent, -1 = the lighter 10 percent.", 1.0f);
		desc.AddMember(&SMmdToonKeyParams::bStatSaturation, 'koss', "OverrideStatSaturation", "Override Stat Saturation",
			"On: Stat Saturation below replaces every material's value (mmd_StatSaturation still wins when set).", false);
		desc.AddMember(&SMmdToonKeyParams::statSaturation, 'ksts', "StatSaturation", "Stat Saturation",
			"Shade chroma in the measured spread: 0 = the rule, +1 = the more saturated 10 percent, -1 = the less saturated.", 0.0f);
		desc.AddMember(&SMmdToonKeyParams::bStatHue, 'kosh', "OverrideStatHue", "Override Stat Hue",
			"On: Stat Hue below replaces every material's value (mmd_StatHue still wins when set).", false);
		desc.AddMember(&SMmdToonKeyParams::statHue, 'ksth', "StatHue", "Stat Hue",
			"Shade hue turn in the measured spread: 0 = the rule, +1 / -1 = the 10 percent turned furthest either way.", 0.0f);
		desc.AddMember(&SMmdToonKeyParams::bShadeMode, 'kosm', "OverrideShadeMode", "Override Shade Mode",
			"On: Shade Mode below replaces every material's value (mmd_ShadeMode still wins when set).", false);
		desc.AddMember(&SMmdToonKeyParams::shadeMode, 'kshm', "ShadeMode", "Shade Mode",
			"Toon: two-tone terminator and cut shadows. Natural: smooth wrapped light and soft shadows through the shade colour ramp.",
			EMmdToonShadeMode::Toon);
	}

	EMmdToonKeySource           source = EMmdToonKeySource::Sun;
	bool                        bShadeStrength = false;
	Schematyc::Range<0, 3, 0, 3> shadeStrength = 1.8f;
	bool                        bStatDepth = false;
	Schematyc::Range<-2, 2, -2, 2> statDepth = 1.0f;
	bool                        bStatSaturation = false;
	Schematyc::Range<-2, 2, -2, 2> statSaturation = 0.0f;
	bool                        bStatHue = false;
	Schematyc::Range<-2, 2, -2, 2> statHue = 0.0f;
	bool                        bShadeMode = false;
	EMmdToonShadeMode           shadeMode = EMmdToonShadeMode::Toon;
};

//! Point modifier settings (used when Type = Point).
struct SMmdToonPointParams
{
	inline bool operator==(const SMmdToonPointParams& r) const
	{
		return (float)radius == (float)r.radius && (float)falloff == (float)r.falloff && action == r.action &&
		       (float)strength == (float)r.strength && (float)useNormal == (float)r.useNormal && (float)softenAmount == (float)r.softenAmount;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdToonPointParams>& desc)
	{
		desc.SetGUID("{114C6F07-AAFB-4DB9-85D5-31028B5339FE}"_cry_guid);
		desc.SetLabel("Point");
		desc.AddMember(&SMmdToonPointParams::action, 'pact', "Action", "Action",
			"Fill: pushes the light value toward lit - opens the shade side and cast / self shadows (hair shadow on the face). Cut: pushes "
			"it toward shade - carves shade into a lit surface (cheek). Applied before the toon threshold, so the edge stays a clean toon "
			"edge (natural mode: a smooth gradient).", EMmdToonAction::Fill);
		desc.AddMember(&SMmdToonPointParams::strength, 'pstr', "Strength", "Strength",
			"0..1 at the centre. In toon mode the edge lies where the modifier passes half: with Strength 1 that is where the falloff "
			"reaches 0.5; below 0.5 a Cut cannot reach a fully lit surface.", 0.8f);
		desc.AddMember(&SMmdToonPointParams::radius, 'prad', "Radius", "Radius",
			"Metres: no effect beyond it (the helper sphere).", 0.5f);
		desc.AddMember(&SMmdToonPointParams::falloff, 'pfal', "Falloff", "Falloff",
			"Exponent of (1 - distance / radius): 1 = linear, higher = tighter around the centre, below 1 = flatter.", 1.0f);
		desc.AddMember(&SMmdToonPointParams::useNormal, 'pnrm', "UseNormal", "Use Normal",
			"0 = distance only (both sides of a surface); 1 = also times a wrapped N.L toward the light position, so only surfaces facing "
			"it are affected (shapes follow the form).", 0.0f);
		desc.AddMember(&SMmdToonPointParams::softenAmount, 'psft', "SoftenAmount", "Soften Amount",
			"Action Soften: how many times wider the lit / shade transition gets at full influence (toon edge, hair / cast shadow edges; "
			"natural mode: the gradient). The terminator does not move.", 6.0f);
	}

	EMmdToonAction              action = EMmdToonAction::Fill;
	Schematyc::Range<0, 1, 0, 1> strength = 0.8f;
	Schematyc::Range<0, 50, 0, 5> radius = 0.5f;
	Schematyc::Range<0, 8, 0, 4> falloff = 1.0f;
	Schematyc::Range<0, 1, 0, 1> useNormal = 0.0f;
	Schematyc::Range<1, 30, 1, 20> softenAmount = 6.0f;
};

//! Area modifier settings (used when Type = Area): a rectangle in the entity's right / up plane facing along its forward axis.
struct SMmdToonAreaParams
{
	inline bool operator==(const SMmdToonAreaParams& r) const
	{
		return action == r.action && (float)strength == (float)r.strength && (float)width == (float)r.width && (float)height == (float)r.height &&
		       (float)radius == (float)r.radius && (float)falloff == (float)r.falloff && (float)useNormal == (float)r.useNormal &&
		       (float)softenAmount == (float)r.softenAmount;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdToonAreaParams>& desc)
	{
		desc.SetGUID("{6F1C2B3A-8D74-4E59-A2B1-3C4D5E6F7A80}"_cry_guid);
		desc.SetLabel("Area");
		desc.AddMember(&SMmdToonAreaParams::action, 'aact', "Action", "Action",
			"Fill: toward lit (a broad soft fill, e.g. on a face). Cut: toward shade. Soften: a wider lit / shade transition.", EMmdToonAction::Fill);
		desc.AddMember(&SMmdToonAreaParams::strength, 'astr', "Strength", "Strength", "0..1 on the panel.", 0.8f);
		desc.AddMember(&SMmdToonAreaParams::width, 'awid', "Width", "Width", "Metres along the entity's right axis (the helper rectangle).", 0.4f);
		desc.AddMember(&SMmdToonAreaParams::height, 'ahei', "Height", "Height", "Metres along the entity's up axis.", 0.4f);
		desc.AddMember(&SMmdToonAreaParams::radius, 'arad', "Radius", "Reach",
			"Metres from the rectangle: no effect further away. Only the side the panel faces (the helper tick, the entity's forward axis) is affected.", 0.6f);
		desc.AddMember(&SMmdToonAreaParams::falloff, 'afal', "Falloff", "Falloff",
			"Exponent of (1 - distance / reach): 1 = linear, higher = tighter around the panel, below 1 = flatter.", 1.0f);
		desc.AddMember(&SMmdToonAreaParams::useNormal, 'anrm', "UseNormal", "Use Normal",
			"1 = times a wrapped N.L toward the closest point of the panel (surfaces turned toward it get more: a broad wrap that follows "
			"the form); 0 = distance only.", 1.0f);
		desc.AddMember(&SMmdToonAreaParams::softenAmount, 'asft', "SoftenAmount", "Soften Amount",
			"Action Soften: how many times wider the lit / shade transition gets at full influence.", 6.0f);
	}

	EMmdToonAction                action = EMmdToonAction::Fill;
	Schematyc::Range<0, 1, 0, 1>  strength = 0.8f;
	Schematyc::Range<0, 20, 0, 2> width = 0.4f;
	Schematyc::Range<0, 20, 0, 2> height = 0.4f;
	Schematyc::Range<0, 50, 0, 5> radius = 0.6f;
	Schematyc::Range<0, 8, 0, 4>  falloff = 1.0f;
	Schematyc::Range<0, 1, 0, 1>  useNormal = 1.0f;
	Schematyc::Range<1, 30, 1, 20> softenAmount = 6.0f;
};

//! Back light settings (used when Type = Back): a rim on the silhouette side facing the light.
struct SMmdToonBackParams
{
	inline bool operator==(const SMmdToonBackParams& r) const
	{
		return source == r.source && (float)width == (float)r.width && (float)strength == (float)r.strength && colourMode == r.colourMode &&
		       colour == r.colour && (float)faceReduce == (float)r.faceReduce && innerEdges == r.innerEdges && bloom == r.bloom;
	}
	static void ReflectType(Schematyc::CTypeDesc<SMmdToonBackParams>& desc)
	{
		desc.SetGUID("{2B7E9A14-5C3D-4F68-8A90-B1C2D3E4F506}"_cry_guid);
		desc.SetLabel("Back");
		desc.AddMember(&SMmdToonBackParams::source, 'bsrc', "DirectionSource", "Direction Source",
			"Opposite Key: behind the key light (its horizontal direction turned round, same height; follows the key, the sun when there is "
			"no key). Own Rotation: the entity's forward axis is the direction the light travels (the helper arrow). Follow Camera: the "
			"entity's rotation read in the camera's horizontal heading (identity = light from the camera; turn it round to light from behind).",
			EMmdToonBackSource::OppositeKey);
		desc.AddMember(&SMmdToonBackParams::width, 'bwid', "Width", "Width",
			"Rim width in pixels at 1080 lines (scaled with the screen height; at most 2 cm in the world).", 3.0f);
		desc.AddMember(&SMmdToonBackParams::strength, 'bstr', "Strength", "Strength",
			"0..1: how far the rim pixels move toward the rim colour.", 1.0f);
		desc.AddMember(&SMmdToonBackParams::colourMode, 'bcmd', "ColourMode", "Colour Mode",
			"Rule: the colour under the rim, lifted (OKLab lightness halfway to white, chroma x 0.6) - works on lit and shade alike. "
			"Custom: blend toward Colour.", EMmdToonRimColour::Rule);
		desc.AddMember(&SMmdToonBackParams::colour, 'bcol', "Colour", "Colour", "Colour Mode Custom: the rim colour (display colour).",
			ColorF(0.6f, 0.8f, 1.0f));
		desc.AddMember(&SMmdToonBackParams::faceReduce, 'bfrd', "FaceReduce", "Face Reduce",
			"0..1: less rim on face skin (the converter's face data; models converted for MmdShade). 0 = the face gets the full rim.", 0.7f);
		desc.AddMember(&SMmdToonBackParams::innerEdges, 'binn', "InnerEdges", "Inner Edges",
			"Off: rim only against what is clearly behind (30 cm or more: background, another character, a limb far in front). On: also "
			"against small depth steps (3 cm: hair over the face, a hand on the body).", false);
		desc.AddMember(&SMmdToonBackParams::bloom, 'bblm', "Bloom", "Bloom",
			"On: the rim goes above display white so the post bloom picks it up (a glow). Off: it stays a flat drawn colour.", false);
	}

	EMmdToonBackSource             source = EMmdToonBackSource::OppositeKey;
	Schematyc::Range<0, 16, 0, 8>  width = 3.0f;
	Schematyc::Range<0, 1, 0, 1>   strength = 1.0f;
	EMmdToonRimColour              colourMode = EMmdToonRimColour::Rule;
	ColorF                         colour = ColorF(0.6f, 0.8f, 1.0f);
	Schematyc::Range<0, 1, 0, 1>   faceReduce = 0.7f;
	bool                           innerEdges = false;
	bool                           bloom = false;
};

class CMmdToonLightComponent final : public IEntityComponent
#ifndef RELEASE
	, public IEntityComponentPreviewer
#endif
{
public:
	static void ReflectType(Schematyc::CTypeDesc<CMmdToonLightComponent>& desc)
	{
		desc.SetGUID("{AF2CCDE3-577C-42E1-8D9D-27ABDC84E020}"_cry_guid);
		desc.SetEditorCategory("Lights");
		desc.SetLabel("MMD Toon Light");
		desc.SetDescription(
			"A light for MmdShade characters only: it never lights the scene and never adds colour, it moves the light value of the "
			"toon ramp. Key: terminator direction and global colour settings (one active; the first enabled by entity name wins). "
			"Point / Area: Fill / Cut / Soften modifier (up to 4 active together, nearest to the camera). Back: rim light on the silhouette "
			"(one active). Console: mmd_toonlight.");
		desc.SetIcon("icons:ObjectTypes/light.ico");
		desc.SetComponentFlags({ IEntityComponent::EFlags::Transform, IEntityComponent::EFlags::Singleton });
		desc.AddMember(&CMmdToonLightComponent::m_bEnabled, 'tlen', "Enabled", "Enabled",
			"Off: this light does nothing (a hidden entity does nothing either).", true);
		desc.AddMember(&CMmdToonLightComponent::m_type, 'tlty', "Type", "Type",
			"Key: direction of the terminator and global colour settings (one active). Point / Area: Fill / Cut / Soften modifier of the light "
			"value. Back: rim light (one active).",
			EMmdToonLightType::Point);
		desc.AddMember(&CMmdToonLightComponent::m_key, 'tlky', "Key", "Key", "Used when Type is Key.", SMmdToonKeyParams());
		desc.AddMember(&CMmdToonLightComponent::m_point, 'tlpt', "Point", "Point", "Used when Type is Point.", SMmdToonPointParams());
		desc.AddMember(&CMmdToonLightComponent::m_area, 'tlar', "Area", "Area", "Used when Type is Area.", SMmdToonAreaParams());
		desc.AddMember(&CMmdToonLightComponent::m_back, 'tlbk', "Back", "Back", "Used when Type is Back.", SMmdToonBackParams());
	}

	CMmdToonLightComponent() = default;
	virtual ~CMmdToonLightComponent() override;

	// IEntityComponent
	virtual void Initialize() override;
	virtual void OnShutDown() override;
#ifndef RELEASE
	virtual IEntityComponentPreviewer* GetPreviewer() override { return this; }
	// IEntityComponentPreviewer
	virtual void SerializeProperties(Serialization::IArchive& archive) override {}
	virtual void Render(const IEntity& entity, const IEntityComponent& component, SEntityPreviewContext& context) const override;
#endif

	//! Gathers the active toon lights and hands them to the renderer (plugin UpdateBeforeRender, every frame, also edit mode).
	static void SubmitAll();
	static const std::vector<CMmdToonLightComponent*>& All();
	//! "name type ..." lines for mmd_toonlight list.
	static void LogAll();

	//! Console setter (mmd_toonlight set): false with a message when the property or value is unknown.
	bool        SetProperty(const char* prop, const char* value, string& message);
	string      Describe() const;
	bool        IsActive() const;

	bool                 m_bEnabled = true;
	EMmdToonLightType    m_type = EMmdToonLightType::Point;
	SMmdToonKeyParams    m_key;
	SMmdToonPointParams  m_point;
	SMmdToonAreaParams   m_area;
	SMmdToonBackParams   m_back;
};

void RegisterMmdToonLightCommands();
void UnregisterMmdToonLightCommands();

} // namespace CryMMD
