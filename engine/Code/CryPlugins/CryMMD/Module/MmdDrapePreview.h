// CryMMD runtime plugin - drape preview of a model's VCloth parts.
//
// MMD Tool > Drape... (or mmd_drapebake): the character is held in its bind pose (a layer -1 pose modifier overrides every joint
// with its default relative transform), the dance clock stops, and every VCloth part simulates from its authored shape with the
// preview's settings - gravity scaled, the pull towards the skinned shape scaled down ("collar hold"; the hard-pinned collar
// particles always hold), the cloth colliders (CA_PROX purpose 1) grown by a margin - so it settles on the body under gravity
// in the viewport. After the settle time the particles are taken (IAttachment::GetVClothParticles, model space = bind space);
// Bake writes them as a capture the converter turns into <name>.drape.json (MmdCore/ClothBake.h). Cancel / Stop puts every
// parameter back. Owned by the MMD Model component, which keeps the clock, the resets and the rebuild.
#pragma once

#include "../Interface/ICryMMDPlugin.h"

#include <CryAnimation/IAttachment.h>
#include <memory>
#include <string>
#include <vector>

struct ICharacterInstance;
struct IAnimationOperatorQueue;

namespace CryMMD
{

class CMmdDrapePreview
{
public:
	enum class EPhase { Off, Settling, Settled };

	bool   Active() const          { return m_phase != EPhase::Off; }
	EPhase Phase() const           { return m_phase; }
	const SMmdDrapeSettings& Settings() const { return m_settings; }
	float  Elapsed() const         { return m_elapsed; }
	float  SpeedCmPerS() const     { return m_speed; }
	int    Particles() const       { return m_particles; }
	int    Cloths() const          { return int(m_cloths.size()); }
	bool   HasSnapshot() const     { return !m_snapshot.empty(); }

	//! Collects the VCloth parts of the character (visible ones only) and their colliders, keeps their parameters and applies the
	//! preview's. False with the reason when the character has no VCloth part to drape.
	bool Start(ICharacterInstance* pChar, const SMmdDrapeSettings& settings, std::string& message);
	//! New settings (applied at once); the caller resets the secondary motion so the cloth starts from its bind shape again.
	void Restart(ICharacterInstance* pChar, const SMmdDrapeSettings& settings);
	//! Parameters and colliders back as they were. pChar null: the character is gone (nothing to put back).
	void Stop(ICharacterInstance* pChar);
	//! The bind-pose modifier for the next character update to start. slot 0: pushed in the entity update (serves the next frame's
	//! update, or this frame's second update when the model runs two); slot 1: pushed right after the second update started (serves
	//! the next frame's first update).
	//! keep: sorted joint ids left as they are (the rope bones physics draws).
	void PushBindPose(ICharacterInstance* pChar, int slot, const std::vector<int32>& keep);
	//! Once per entity update after the reset settled (`simulating`: the cloth runs, not forced to its skinned shape): settle timer,
	//! the damping ramp near its end, particle speed, and the snapshot when the settle time is over.
	void Update(ICharacterInstance* pChar, float frameTime, bool simulating);
	//! The capture file for `mmdconv model --drape-capture` (the snapshot; without one the particles now). False with the reason.
	bool WriteCapture(ICharacterInstance* pChar, const std::string& absPath, const char* cdf, std::string& message) const;

private:
	struct SCloth
	{
		std::string   name;
		IAttachment*  pAtt = nullptr;
		SVClothParams original;
	};
	struct SProxy
	{
		std::string name;
		Vec4        original;
	};
	void Apply(ICharacterInstance* pChar, float frictionRamp);
	bool ReadParticles(ICharacterInstance* pChar, std::vector<std::vector<Vec3>>& out) const;

	EPhase                     m_phase = EPhase::Off;
	SMmdDrapeSettings          m_settings;
	std::vector<SCloth>        m_cloths;
	std::vector<SProxy>        m_proxies;
	float                      m_elapsed = 0.0f;
	float                      m_speed = 0.0f;        //!< particle speed (95th percentile), cm/s, smoothed
	float                      m_maxSpeed = 0.0f;     //!< largest particle speed of the last update, cm/s
	float                      m_appliedRamp = -1.0f;
	int                        m_particles = 0;
	std::vector<std::vector<Vec3>> m_last;            //!< particles of the last update (speed)
	std::vector<std::vector<Vec3>> m_snapshot;        //!< the settled particles (taken at the settle time)
	std::shared_ptr<IAnimationOperatorQueue> m_queue[2];
	std::vector<int32>         m_keep;                //!< joints the last push left alone (ropes)
	float                      m_poseCheck = 0.0f;
	bool                       m_poseWarned = false;
	float                      m_poseDeviation = 0.0f;  //!< largest joint distance from its default position, m (last check)
};

} // namespace CryMMD
