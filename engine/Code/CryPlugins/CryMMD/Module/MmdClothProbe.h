// CryMMD runtime plugin - measurement probe for VCloth 2.
//
// The engine offers no public interface that returns the simulated particles of a CA_VCLOTH attachment
// (IAttachmentSkin::GetRandomPoints skins the render mesh with the bone skinning data, not the cloth;
// §1.6). The self-test reads them through the engine's own class
// definitions (CryAnimation/AttachmentVCloth.h, compiled with the same settings as CryAnimation in this solution).
// Measurement only: nothing is written, the cloth is not changed, no production path depends on it.
#pragma once

#include <vector>

struct IAttachment;

namespace CryMMD
{

//! Copies the particle positions of a CA_VCLOTH attachment (character space: rotated with the character, not
//! translated - AttachmentVCloth.cpp UpdateSimulation, translationBlend 0). Returns false for any other attachment
//! or an uninitialised cloth.
bool ReadVClothParticles(IAttachment* pAttachment, std::vector<Vec3>& out);

//! One-line state of a CA_VCLOTH attachment for the log (particle count, pinned count, non-finite count, previous
//! substep dt, first particle's position / skinned / previous position).
string DescribeVCloth(IAttachment* pAttachment);

//! The time accumulator of a CA_PROW row (CPendulaRow::m_fTimeAccumulator): the row integrates in an
//! update when it reaches 1 / ROW_FPS, and gives that back. -1 for any other attachment. Measurement only.
float ReadRowAccumulator(IAttachment* pAttachment);

} // namespace CryMMD
