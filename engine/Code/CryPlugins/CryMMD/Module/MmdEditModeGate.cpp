#include "StdAfx.h"
#include "MmdEditModeGate.h"

namespace CryMMD
{

CRYREGISTER_CLASS(CMmdEditModeGate)

bool CMmdEditModeGate::Execute(const SAnimationPoseModifierParams& params)
{
	// animation job, after PhysicsSync, before the pendulum / row commands
	if (!m_state || !params.pCharacterInstance || m_state->restoreRuns.load() == 0)
		return false;
	const uint32 mode = params.pCharacterInstance->GetCharEditMode();
	if (mode == 0)
		return false;   // already cleared (the modifier was pushed twice for this update) or nothing to hide
	m_state->saved = mode;
	m_state->armed = true;
	params.pCharacterInstance->SetCharEditMode(0);
	++m_state->cleared;
	return false;   // the pose is not changed
}

float CMmdEditModeRestore::GetRadiusSqr() const
{
	// animation job, CAttachmentManager::UpdateSockets: after every attachment command
	if (m_state)
	{
		++m_state->restoreRuns;
		if (m_state->armed.exchange(false) && m_pChar)
			m_pChar->SetCharEditMode(m_state->saved);
	}
	return 0.0f;   // never visible: no simulation, no render (AttachmentBone.cpp:138-152)
}

} // namespace CryMMD
