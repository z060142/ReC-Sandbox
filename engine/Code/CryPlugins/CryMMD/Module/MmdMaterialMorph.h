// CryMMD runtime: PMX material morphs per entity instance.
//
// Data: <model>.mmdmorph.xml next to the .cdf (mmdconv, only for models that have material morphs): per PMX material its
// base values, per material morph its offsets and weight joint "<id>_mmdMaterial", per group morph that reaches material
// morphs its flattened references. Models imported by an older version have no file: nothing happens.
//
// Weights: the local t.x of each weight joint in the character's pose (the baked motion carries every material morph's
// weight with the group morphs expanded, exactly as the vertex morph joints), plus the runtime overrides of `mmd_morph`.
//
// Materials: every skin / cloth attachment gets a per-instance clone of its material (IMaterialManager::CloneMultiMaterial,
// set as the attachment object's replacement material), so two entities of one model never affect each other and the .mtl
// on disk is untouched. A material an offset reaches is written each time its weights change: diffuse colour (Illum and
// MmdFlat), opacity, MmdFlat Outline Color / Opacity / Width; the same on the Outside hull's sub-material. A result with
// alpha 0 swaps the sub-material for a NoDraw one (no colour, depth, shadow or outline); the hull's sub-material too when the
// edge is invisible. With no weight changing the per-frame cost is reading one joint per material morph.
#pragma once

#include "../Core/MmdCore/MaterialMorph.h"
#include "../Interface/ICryMMDPlugin.h"

#include <Cry3DEngine/IMaterial.h>

#include <string>
#include <vector>

struct ICharacterInstance;

namespace CryMMD
{

//! writes the public parameters of `params` whose sub-material index is `sub` into pSub's resources - only those its shader
//! has; a parameter the .mtl did not list is added - and updates its constants. Returns how many were written.
int WriteShaderParams(IMaterial* pSub, const SMmdMaterialParam* params, int count, int sub);

class CMmdMaterialMorphs
{
public:
	//! Reads <cdf>.mmdmorph.xml (replaces <cdf extension> with mmdmorph.xml); false when the model has none (then empty).
	bool Load(const char* cdf);
	bool Empty() const                { return m_morphs.empty(); }
	int  MorphCount() const           { return int(m_morphs.size()); }
	//! Clones are needed: the model has material morphs, or a part switch hides materials.
	bool Needed() const               { return !m_morphs.empty() || m_anyHidden; }
	//! Clones are on the attachments (Update must keep running to put hidden materials back).
	bool Bound() const                { return !m_clones.empty(); }

	// part switches
	//! Sub-materials (indices of the model's .mtl) drawn NoDraw - colour, depth, shadow and the Outside hull - whatever the morphs
	//! say. An empty list shows them again. Kept across Load (the component sets it again after a reload).
	void SetHiddenMaterials(const std::vector<int>& subs);
	//! A visibility morph switched on as a part toggle: its weight is 1 whatever the dance or an override says.
	void SetMorphToggle(int morph, bool on);
	bool MorphToggle(int morph) const { return morph >= 0 && morph < int(m_morphs.size()) && m_morphs[size_t(morph)].toggled; }
	//! The morph only switches materials off or on: every offset changes nothing but the diffuse / edge alpha, by +-1 (add) or x0
	//! (multiply), and at least one hides a material (e.g. coat / hair ornament "...消し" morphs).
	bool IsVisibilityMorph(int morph) const;
	//! sub-material i is drawn NoDraw now (alpha 0 from the morphs, or a part switch) - as written by the last Update; false
	//! while no clone is bound.
	bool SubHidden(int i) const
	{
		return !m_clones.empty() && i >= 0 && i < int(m_clones.front().subs.size()) && m_clones.front().subs[size_t(i)].hidden;
	}
	const char* MorphId(int morph) const       { return m_morphs[size_t(morph)].name.c_str(); }
	const char* MorphOriginal(int morph) const { return m_morphs[size_t(morph)].original.c_str(); }

	//! Clones the attachments' materials of pChar and sets the clones as replacement materials (nothing for an empty set).
	void Bind(ICharacterInstance* pChar);
	//! Per frame after the pose of the shown frame is final: rebinds after a character change, re-clones once a second check
	//! finds a changed source material (checkSources), reads the weights and applies what changed.
	void Update(ICharacterInstance* pChar, bool checkSources);
	//! Takes the clones off the attachments of pCharAlive (the bound instance, still alive) and forgets everything bound.
	void Release(ICharacterInstance* pCharAlive);
	//! Forgets the data and the binding (a new model).
	void Clear();

	//! For the Outside hull: the material whose sub-material i the hull copies (our shown sub-material when pMulti is one of our
	//! clones, else pMulti's own), and the material whose signature tells an edit (the .mtl material behind our clone).
	IMaterial* ShownSub(IMaterial* pMulti, int i) const;
	IMaterial* SourceOf(IMaterial* pMtl) const;

	//! (MMD Material tool): public parameters set live on the .mtl material `pSource`: written into our clones of it (and their
	//! Outside hull sub-materials), the values a morph starts from follow, and the source's signature is taken again (no re-clone).
	void OnSourceParams(IMaterial* pSource, const SMmdMaterialParam* params, int count);

	//! Runtime weight override (mmd_morph) by the morph's id, its PMX name (UTF-8) or its PMX index; a group morph adds its
	//! references. Not saved. Returns false with a message when the name is unknown.
	bool SetOverride(const char* name, float weight, string& message);
	bool ClearOverride(const char* name, string& message);
	void ClearOverrides();
	//! One line per morph / group: name, PMX name, weight now, override.
	string Describe() const;

private:
	struct SMorph
	{
		string name, original, joint;
		int    pmxIndex = -1;
		int    jointId = -1;
		bool   overridden = false;
		float  overrideWeight = 0.0f;
		bool   toggled = false;  //!< part toggle: weight 1
		std::vector<mmd::matmorph::Offset> offsets;
	};
	struct SGroup
	{
		string name, original;
		int    pmxIndex = -1;
		bool   overridden = false;
		float  overrideWeight = 0.0f;
		std::vector<std::pair<int, float>> refs; //!< index into m_morphs, weight
	};
	struct SBase
	{
		float v[mmd::matmorph::kValueCount] = {};
		bool  blend = false;
		bool  affected = false;  //!< some offset can reach it
	};
	//! What a sub-material of our clone looked like when cloned (the .mtl values), and what we wrote last.
	struct SSub
	{
		ColorF diffuse = ColorF(1, 1, 1, 1);
		float  opacity = 1.0f;
		ColorF outlineColor = ColorF(0, 0, 0, 1);
		float  outlineOpacity = 1.0f;
		float  outlineWidth = 1.5f;
		bool   modified = false;
		bool   hidden = false;
		bool   hullHidden = false;
		float  last[12] = {};      //!< the values written last (skips writes of an unchanged result)
	};
	struct SClone
	{
		_smart_ptr<IMaterial> source;
		_smart_ptr<IMaterial> clone;
		uint32                sourceSig = 0;
		std::vector<_smart_ptr<IMaterial>> shown;     //!< the clone's own sub-materials (swapped for NoDraw while hidden)
		std::vector<SSub>     subs;
		IMaterial*            hull = nullptr;         //!< the overlay material last seen on our attachments (not owned)
		std::vector<_smart_ptr<IMaterial>> hullShown; //!< its sub-materials as built
		bool                  dirty = true;
	};

	void   BindClones(ICharacterInstance* pChar);
	void   ApplyClone(SClone& c, ICharacterInstance* pChar);
	void   ApplySub(SClone& c, int i, const mmd::matmorph::Accum* pAccum);
	IMaterial* NoDraw();
	int    FindMorph(const char* name) const;
	int    FindGroup(const char* name) const;

	std::vector<SBase>  m_base;
	std::vector<SMorph> m_morphs;
	std::vector<SGroup> m_groups;
	string              m_file;

	ICharacterInstance* m_pChar = nullptr;   //!< the bound instance
	std::vector<string> m_attachments;       //!< attachments that carry a clone
	std::vector<SClone> m_clones;
	_smart_ptr<IMaterial> m_noDraw;

	ICharacterInstance* m_pBoundChar = nullptr; //!< the instance BindClones last ran for
	std::vector<char>   m_forceHidden;       //!< per sub-material, hidden by a part switch
	bool                m_anyHidden = false;
	std::vector<float>  m_weights;           //!< effective weight per morph, last applied
	std::vector<mmd::matmorph::Accum> m_accum;
	bool                m_forceApply = true;
};

} // namespace CryMMD
