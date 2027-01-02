// CryMMD runtime plugin - keeps the engine's character-editor debug text off an MMD character.
//
// CMmdCharSim sets CA_CharacterAuxEditor on every MMD character: the main-thread parts of a character update need it (physics sync
// and the rope write-back in the edit viewport, a second update in the same frame). Inside the animation job, after the physics
// sync, the flag only decides whether the pendulum / row simulation draws its red setup labels ("Capsule for '...' starts inside
// of proxy", SocketSimulation.cpp:170-175, AttachmentPRow.cpp:336-341). The gate clears the character's edit mode for exactly that
// part of the job and puts it back before the job ends:
//  - CMmdEditModeGate, a layer -1 pose modifier: runs after PhysicsSync and before the attachments' commands (pendulums, rows)
//    (SkeletonAnim_Commands.cpp:327-347) - saves the mode and sets it to 0;
//  - CMmdEditModeRestore, the object of an invisible CA_BONE attachment "mmdgate_restore": its GetRadiusSqr() is called only from
//    CAttachmentBONE::Update, i.e. in CAttachmentManager::UpdateSockets, the last step of the same job
//    (CharacterInstanceProcessing.cpp:107) - puts the saved mode back.
// Everything outside the attachment phase of the job (Start, Finish, the render) sees the mode as before. cvar mmd_DebugText 1 stops
// pushing the gate (the engine's labels are drawn again).
#pragma once

#include <CryAnimation/IAnimationPoseModifier.h>
#include <CryAnimation/IAttachment.h>
#include <CryExtension/ClassWeaver.h>

#include <atomic>
#include <memory>

namespace CryMMD
{

//! State shared by the gate (job: clear) and the restore object (job: put back) of one character.
struct SMmdEditModeGateState
{
	std::atomic<uint32> saved { 0 };
	std::atomic<bool>   armed { false };
	//! Updates in which the restore hook ran; the gate clears the mode only once the hook is known to run (the attachment is
	//! in the manager's processing ranges), so the mode can never be left cleared.
	std::atomic<int>    restoreRuns { 0 };
	std::atomic<int>    cleared { 0 };   //!< updates in which the gate cleared the mode (mmd_status)
};

class CMmdEditModeGate final : public IAnimationPoseModifier
{
public:
	CRYINTERFACE_BEGIN()
	CRYINTERFACE_ADD(IAnimationPoseModifier)
	CRYINTERFACE_END()

	CRYGENERATE_CLASS_GUID(CMmdEditModeGate, "AnimationPoseModifier_CryMMD_EditModeGate", "5c0e8f2a-7b41-4d93-a6e2-19f3c8d04b7e"_cry_guid);

	CMmdEditModeGate() = default;
	virtual ~CMmdEditModeGate() {}

	void SetState(const std::shared_ptr<SMmdEditModeGateState>& state) { m_state = state; }

	// IAnimationPoseModifier
	virtual bool Prepare(const SAnimationPoseModifierParams& params) override { return true; }
	virtual bool Execute(const SAnimationPoseModifierParams& params) override;
	virtual void Synchronize() override {}
	virtual void GetMemoryUsage(ICrySizer* pSizer) const override { pSizer->AddObject(this, sizeof(*this)); }

private:
	std::shared_ptr<SMmdEditModeGateState> m_state;
};

//! Object of the restore attachment: no geometry, no render node, no physics, never visible (radius 0).
class CMmdEditModeRestore final : public IAttachmentObject
{
public:
	CMmdEditModeRestore(ICharacterInstance* pChar, const std::shared_ptr<SMmdEditModeGateState>& state) : m_pChar(pChar), m_state(state) {}

	virtual EType      GetAttachmentType() override                          { return eAttachment_Effect; }   // a type the range sort accepts
	virtual void       ProcessAttachment(IAttachment* pIAttachment) override {}
	virtual AABB       GetAABB() const override                              { return AABB(Vec3(ZERO), Vec3(ZERO)); }
	virtual float      GetRadiusSqr() const override;
	virtual IMaterial* GetBaseMaterial(uint32 nLOD) const override           { return nullptr; }
	virtual void       SetReplacementMaterial(IMaterial* pMaterial, uint32 nLOD) override {}
	virtual IMaterial* GetReplacementMaterial(uint32 nLOD) const override    { return nullptr; }
	virtual void       Release() override                                    { delete this; }

private:
	ICharacterInstance*                    m_pChar;   //!< owns the attachment, so it outlives this object
	std::shared_ptr<SMmdEditModeGateState> m_state;
};

//! Name of the restore attachment (CMmdCharSim::Init).
constexpr const char* kMmdEditModeRestoreAttachment = "mmdgate_restore";

} // namespace CryMMD
