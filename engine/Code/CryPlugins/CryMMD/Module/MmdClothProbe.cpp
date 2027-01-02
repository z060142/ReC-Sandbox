// CryMMD runtime plugin - measurement probe for VCloth 2 (see MmdClothProbe.h).
#include "StdAfx.h"
#include "MmdClothProbe.h"

// CryAnimation private headers (include path set for this file only), in the order of CryAnimation/stdafx.h
#include "AnimationBase.h"
#include "AttachmentVCloth.h"
#include "AttachmentPRow.h"

namespace
{
// Access to private members through an explicit template instantiation (access checking does not apply to the
// template arguments of an explicit instantiation, [temp.explicit]): read-only use below.
template<typename Tag, typename Tag::type M>
struct SProbe
{
	friend typename Tag::type Member(Tag) { return M; }
};

struct TagPiece { typedef CClothPiece CAttachmentVCLOTH::* type; friend type Member(TagPiece); };
struct TagSim   { typedef CClothSimulator CClothPiece::* type;    friend type Member(TagSim); };
struct TagCount { typedef int CClothSimulator::* type;            friend type Member(TagCount); };
struct TagHot   { typedef SParticleHot* CClothSimulator::* type;  friend type Member(TagHot); };

template struct SProbe<TagPiece, &CAttachmentVCLOTH::m_clothPiece>;
template struct SProbe<TagSim, &CClothPiece::m_simulator>;
template struct SProbe<TagCount, &CClothSimulator::m_nVtx>;
template struct SProbe<TagHot, &CClothSimulator::m_particlesHot>;
struct TagCold  { typedef SParticleCold* CClothSimulator::* type; friend type Member(TagCold); };
struct TagDtPrev { typedef float CClothSimulator::* type;          friend type Member(TagDtPrev); };
template struct SProbe<TagCold, &CClothSimulator::m_particlesCold>;
template struct SProbe<TagDtPrev, &CClothSimulator::m_dtPrev>;
} // namespace

namespace CryMMD
{

bool ReadVClothParticles(IAttachment* pAttachment, std::vector<Vec3>& out)
{
	out.clear();
	if (!pAttachment || pAttachment->GetType() != CA_VCLOTH)
		return false;
	CAttachmentVCLOTH*     pCloth = static_cast<CAttachmentVCLOTH*>(static_cast<SAttachmentBase*>(pAttachment));
	const CClothPiece&     piece = pCloth->*Member(TagPiece());
	const CClothSimulator& sim = piece.*Member(TagSim());
	const int              n = sim.*Member(TagCount());
	const SParticleHot*    hot = sim.*Member(TagHot());
	if (n <= 0 || !hot)
		return false;
	out.reserve(size_t(n));
	for (int i = 0; i < n; ++i)
		out.push_back(Vec3(hot[i].pos));
	return true;
}

string DescribeVCloth(IAttachment* pAttachment)
{
	if (!pAttachment || pAttachment->GetType() != CA_VCLOTH)
		return "not a vcloth";
	CAttachmentVCLOTH*     pCloth = static_cast<CAttachmentVCLOTH*>(static_cast<SAttachmentBase*>(pAttachment));
	const CClothPiece&     piece = pCloth->*Member(TagPiece());
	const CClothSimulator& sim = piece.*Member(TagSim());
	const int              n = sim.*Member(TagCount());
	const SParticleHot*    hot = sim.*Member(TagHot());
	const SParticleCold*   cold = sim.*Member(TagCold());
	if (n <= 0 || !hot || !cold)
		return string().Format("n=%d (not initialised)", n);
	int attached = 0, bad = 0;
	for (int i = 0; i < n; ++i)
	{
		attached += cold[i].bAttached ? 1 : 0;
		bad += hot[i].pos.IsValid() ? 0 : 1;
	}
	return string().Format("n=%d attached=%d nonfinite=%d dtPrev=%g pos0=(%g %g %g) skinned0=(%g %g %g) prev0=(%g %g %g)", n, attached, bad,
		sim.*Member(TagDtPrev()), hot[0].pos.x, hot[0].pos.y, hot[0].pos.z, cold[0].skinnedPos.x, cold[0].skinnedPos.y, cold[0].skinnedPos.z,
		cold[0].prevPos.x, cold[0].prevPos.y, cold[0].prevPos.z);
}

float ReadRowAccumulator(IAttachment* pAttachment)
{
	// CA_PROW: GetRowParams() returns the attachment's CPendulaRow (AttachmentPRow.h, m_rowparams); its time accumulator
	// decides whether the row integrates in an update (AttachmentPRow.cpp:262, 310, 509). Read only.
	if (!pAttachment || pAttachment->GetType() != CA_PROW)
		return -1.0f;
	return static_cast<const CPendulaRow&>(pAttachment->GetRowParams()).m_fTimeAccumulator;
}

} // namespace CryMMD
