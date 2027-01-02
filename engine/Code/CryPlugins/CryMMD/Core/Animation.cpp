#include "MmdCore/Animation.h"

#include "MmdCore/Naming.h"
#include "MmdCore/Sjis.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace mmd
{

const char* NameMatchName(NameMatch m)
{
	switch (m)
	{
	case NameMatch::Exact:      return "exact";
	case NameMatch::Truncated:  return "truncated";
	case NameMatch::Normalized: return "normalized";
	case NameMatch::Ambiguous:  return "ambiguous";
	default:                    return "none";
	}
}

// ---------------------------------------------------------------- bezier

BezierCurve BezierCurve::FromBytes(std::uint8_t x1, std::uint8_t y1, std::uint8_t x2, std::uint8_t y2)
{
	BezierCurve c;
	c.x1 = x1 / 127.0;
	c.y1 = y1 / 127.0;
	c.x2 = x2 / 127.0;
	c.y2 = y2 / 127.0;
	return c;
}

namespace
{
inline double Cubic(double t, double p1, double p2)
{
	const double it = 1.0 - t;
	return 3.0 * it * it * t * p1 + 3.0 * it * t * t * p2 + t * t * t;
}
} // namespace

double BezierCurve::X(double t) const { return Cubic(t, x1, x2); }
double BezierCurve::Y(double t) const { return Cubic(t, y1, y2); }

double BezierCurve::SolveT(double x) const
{
	if (x <= 0.0)
		return 0.0;
	if (x >= 1.0)
		return 1.0;
	// X is non-decreasing on [0,1] for control x in [0,1]: bisection to double precision (at least 1e-7
	// in t is needed; 60 halvings give < 1e-18).
	double lo = 0.0, hi = 1.0;
	for (int i = 0; i < 60; ++i)
	{
		const double mid = 0.5 * (lo + hi);
		if (X(mid) < x)
			lo = mid;
		else
			hi = mid;
	}
	return 0.5 * (lo + hi);
}

// ---------------------------------------------------------------- names

NameResolver::NameResolver(const std::vector<std::string>& modelNames, std::size_t vmdFieldSize) : m_names(modelNames)
{
	m_truncated.reserve(modelNames.size());
	m_normalized.reserve(modelNames.size());
	m_truncatedNormalized.reserve(modelNames.size());
	for (const std::string& n : modelNames)
	{
		const std::string t = TruncateLikeVmdField(n, vmdFieldSize);
		m_truncated.push_back(t);
		m_normalized.push_back(NormalizeMmdName(n));
		m_truncatedNormalized.push_back(t.empty() ? std::string() : NormalizeMmdName(t));
	}
}

int NameResolver::Resolve(const std::string& vmdName, NameMatch& match) const
{
	match = NameMatch::None;
	if (vmdName.empty())
		return -1;
	// 1. exact bytes; the first model bone of that name wins (as MMD and saba look names up)
	for (std::size_t i = 0; i < m_names.size(); ++i)
		if (m_names[i] == vmdName)
		{
			match = NameMatch::Exact;
			return static_cast<int>(i);
		}
	auto unique = [&](const std::vector<std::string>& keys, const std::string& key, NameMatch kind) -> int {
		int found = -1;
		for (std::size_t i = 0; i < keys.size(); ++i)
			if (!keys[i].empty() && keys[i] == key)
			{
				if (found >= 0 && m_names[static_cast<std::size_t>(found)] != m_names[i])
				{
					match = NameMatch::Ambiguous;
					return -2;
				}
				if (found < 0)
					found = static_cast<int>(i);
			}
		if (found >= 0)
			match = kind;
		return found;
	};
	// 2. the model name cut to the VMD field size
	int r = unique(m_truncated, vmdName, NameMatch::Truncated);
	if (r != -1)
		return r < 0 ? -1 : r;
	// 3. normalised form (half/full width, ＩＫ/IK) of the full or the truncated model name
	const std::string norm = NormalizeMmdName(vmdName);
	r = unique(m_normalized, norm, NameMatch::Normalized);
	if (r != -1)
		return r < 0 ? -1 : r;
	r = unique(m_truncatedNormalized, norm, NameMatch::Normalized);
	return r < 0 ? -1 : r;
}

// ---------------------------------------------------------------- binding

namespace
{
template<class Key, class Src>
void SortAndDedupe(std::vector<std::pair<std::size_t, Src>>& keys, std::size_t& duplicates)
{
	// keys: (file order, source key). Stable by frame; among equal frames the later file entry wins.
	std::stable_sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.second->frame < b.second->frame; });
	std::vector<std::pair<std::size_t, Src>> out;
	out.reserve(keys.size());
	for (const auto& k : keys)
	{
		if (!out.empty() && out.back().second->frame == k.second->frame)
		{
			out.back() = k; // stable sort keeps file order inside a frame: the last one wins
			++duplicates;
		}
		else
			out.push_back(k);
	}
	keys.swap(out);
}

double OffAxisDegrees(const DQuat& q, const Vec3& axis)
{
	// Angle of the swing part when q is decomposed into twist about axis * swing.
	const DVec3 a = DVec3(axis.x, axis.y, axis.z).Normalized();
	if (a.Length() == 0.0)
		return 0.0;
	const DVec3  v(q.x, q.y, q.z);
	const DVec3  p = a * v.Dot(a);
	const DQuat  twist = DQuat(p.x, p.y, p.z, q.w).Normalized();
	const DQuat  swing = q * twist.Conjugate();
	return RotationDifferenceDegrees(swing, DQuat());
}
} // namespace

bool MotionBinding::MorphHasTrack(int morph) const
{
	for (const auto& m : m_morphs)
		if (m.first == morph)
			return true;
	return false;
}

Expected<MotionBinding> MotionBinding::Bind(const VmdMotion& motion, const MmdRig& rig, IConvertListener* listener)
{
	MotionBinding b;
	b.m_boneCount = rig.bones.size();
	b.m_morphCount = rig.morphs.size();
	b.m_lastFrame = static_cast<int>(motion.LastFrameBody());

	auto diag = [&](Severity s, const char* code, const std::string& msg, const std::string& where) {
		if (listener)
			listener->OnDiagnostic(Diagnostic{ s, code, msg, where });
	};

	std::vector<std::string> boneNames, morphNames;
	for (const RigBone& rb : rig.bones)
		boneNames.push_back(rb.name);
	for (const RigMorph& rm : rig.morphs)
		morphNames.push_back(rm.name);
	const NameResolver bones15(boneNames, 15), bones20(boneNames, 20), morphs15(morphNames, 15);

	// ---- bone tracks, grouped by VMD name in order of first appearance
	{
		std::map<std::string, std::size_t>                                         index;
		std::vector<std::pair<std::string, std::vector<std::pair<std::size_t, const VmdBoneKey*>>>> tracks;
		for (std::size_t i = 0; i < motion.bones.size(); ++i)
		{
			const VmdBoneKey& k = motion.bones[i];
			auto              it = index.find(k.name);
			if (it == index.end())
			{
				it = index.emplace(k.name, tracks.size()).first;
				tracks.emplace_back(k.name, std::vector<std::pair<std::size_t, const VmdBoneKey*>>());
			}
			tracks[it->second].second.emplace_back(i, &k);
		}
		std::vector<char> boneHasTrack(rig.bones.size(), 0);
		for (auto& t : tracks)
		{
			TrackReport rep;
			rep.name = t.first;
			rep.keys = t.second.size();
			SortAndDedupe<BoneKey>(t.second, rep.duplicateFrames);
			rep.firstFrame = static_cast<int>(t.second.front().second->frame);
			rep.lastFrame = static_cast<int>(t.second.back().second->frame);
			for (const auto& k : t.second)
			{
				const VmdBoneKey& v = *k.second;
				if (v.position.x != 0.0f || v.position.y != 0.0f || v.position.z != 0.0f || v.rotation.x != 0.0f || v.rotation.y != 0.0f || v.rotation.z != 0.0f)
					rep.leavesIdentity = true;
			}
			NameMatch  match = NameMatch::None;
			const int  bone = bones15.Resolve(t.first, match);
			rep.match = match;
			if (bone >= 0 && boneHasTrack[static_cast<std::size_t>(bone)])
			{
				rep.note = "a second VMD track resolves to the same bone; the first track is used";
				diag(Severity::Warning, "MMD-VMD-TRACK-DUP", "VMD track '" + t.first + "' resolves to bone '" + rig.bones[static_cast<std::size_t>(bone)].name + "', which already has a track; skipped", "bone:" + std::to_string(bone));
				b.m_boneReports.push_back(rep);
				continue;
			}
			if (bone < 0)
			{
				if (match == NameMatch::Ambiguous)
					rep.note = "normalised name fits several model bones; not guessed";
				b.m_boneReports.push_back(rep);
				continue;
			}
			rep.target = bone;
			boneHasTrack[static_cast<std::size_t>(bone)] = 1;
			const RigBone& rb = rig.bones[static_cast<std::size_t>(bone)];
			if (rb.PhysicsDriven())
				rep.note = "physics-driven bone (rigid body mode " + std::to_string(rb.physicsMode) + "): keys are overridden (stays at bind under its parent)";

			std::vector<BoneKey> keys;
			keys.reserve(t.second.size());
			double maxT = 0.0, maxOffAxis = 0.0;
			for (std::size_t ki = 0; ki < t.second.size(); ++ki)
			{
				const VmdBoneKey& v = *t.second[ki].second;
				BoneKey           k;
				k.frame = static_cast<int>(v.frame);
				k.translation = DVec3(v.position.x, v.position.y, v.position.z);
				DQuat q(v.rotation.x, v.rotation.y, v.rotation.z, v.rotation.w);
				const double len = q.Length();
				if (!(len > 0.0) || !std::isfinite(len))
				{
					q = DQuat();
					++b.m_nonUnitRotations;
				}
				else
				{
					if (std::fabs(len - 1.0) > 1e-3)
						++b.m_nonUnitRotations;
					q = q.Normalized(); // stored keys are normalised
				}
				k.rotation = q;
				// Interpolation block: for channel c (x, y, z, rotation) the control points are bytes
				// [c] (x1), [4+c] (y1), [8+c] (x2), [12+c] (y2) of the first 16 bytes.
				for (int c = 0; c < 4; ++c)
					k.curve[c] = BezierCurve::FromBytes(v.interpolation[c], v.interpolation[4 + c], v.interpolation[8 + c], v.interpolation[12 + c]);
				maxT = std::max(maxT, k.translation.Length());
				if (rb.FixedAxis())
					maxOffAxis = std::max(maxOffAxis, OffAxisDegrees(k.rotation, rb.fixedAxis));
				keys.push_back(k);
			}
			if (!rb.Movable() && maxT > 0.0)
			{
				b.m_fixedTranslations.emplace_back(bone, maxT);
				diag(Severity::Info, "MMD-VMD-FIXED-MOVE", "translation keys on non-movable bone '" + rb.name + "' (max " + std::to_string(maxT) + " units) are applied", "bone:" + std::to_string(bone));
			}
			if (rb.FixedAxis() && maxOffAxis > 1e-3)
			{
				b.m_offAxis.emplace_back(bone, maxOffAxis);
				diag(Severity::Info, "MMD-VMD-OFF-AXIS", "rotation keys on fixed-axis bone '" + rb.name + "' leave the axis by up to " + std::to_string(maxOffAxis) + " degrees; applied as stored", "bone:" + std::to_string(bone));
			}
			b.m_bones.emplace_back(bone, std::move(keys));
			b.m_boneReports.push_back(rep);
		}
	}

	// ---- morph tracks
	{
		std::map<std::string, std::size_t>                                                          index;
		std::vector<std::pair<std::string, std::vector<std::pair<std::size_t, const VmdMorphKey*>>>> tracks;
		for (std::size_t i = 0; i < motion.morphs.size(); ++i)
		{
			const VmdMorphKey& k = motion.morphs[i];
			auto               it = index.find(k.name);
			if (it == index.end())
			{
				it = index.emplace(k.name, tracks.size()).first;
				tracks.emplace_back(k.name, std::vector<std::pair<std::size_t, const VmdMorphKey*>>());
			}
			tracks[it->second].second.emplace_back(i, &k);
		}
		std::vector<char> has(rig.morphs.size(), 0);
		for (auto& t : tracks)
		{
			TrackReport rep;
			rep.name = t.first;
			rep.keys = t.second.size();
			SortAndDedupe<MorphKey>(t.second, rep.duplicateFrames);
			rep.firstFrame = static_cast<int>(t.second.front().second->frame);
			rep.lastFrame = static_cast<int>(t.second.back().second->frame);
			for (const auto& k : t.second)
				if (k.second->weight != 0.0f)
					rep.leavesIdentity = true;
			NameMatch match = NameMatch::None;
			const int morph = morphs15.Resolve(t.first, match);
			rep.match = match;
			if (morph < 0 || has[static_cast<std::size_t>(morph)])
			{
				if (morph >= 0)
					rep.note = "a second VMD track resolves to the same morph; the first track is used";
				else if (match == NameMatch::Ambiguous)
					rep.note = "normalised name fits several model morphs; not guessed";
				b.m_morphReports.push_back(rep);
				continue;
			}
			has[static_cast<std::size_t>(morph)] = 1;
			rep.target = morph;
			std::vector<MorphKey> keys;
			for (const auto& k : t.second)
				keys.push_back(MorphKey{ static_cast<int>(k.second->frame), k.second->weight });
			b.m_morphs.emplace_back(morph, std::move(keys));
			b.m_morphReports.push_back(rep);
		}
	}

	// ---- IK enable keys (names are IK bone names in 20-byte fields)
	{
		std::map<std::string, std::size_t>                                           index;
		std::vector<std::pair<std::string, std::vector<std::pair<std::size_t, IkKey>>>> tracks;
		std::size_t order = 0;
		for (const VmdShowIkKey& sk : motion.showIk)
			for (const VmdIkState& s : sk.ik)
			{
				auto it = index.find(s.name);
				if (it == index.end())
				{
					it = index.emplace(s.name, tracks.size()).first;
					tracks.emplace_back(s.name, std::vector<std::pair<std::size_t, IkKey>>());
				}
				tracks[it->second].second.emplace_back(order++, IkKey{ static_cast<int>(sk.frame), s.enabled });
			}
		std::vector<char> has(rig.bones.size(), 0);
		for (auto& t : tracks)
		{
			TrackReport rep;
			rep.name = t.first;
			rep.keys = t.second.size();
			std::stable_sort(t.second.begin(), t.second.end(), [](const auto& a, const auto& c) { return a.second.frame < c.second.frame; });
			std::vector<IkKey> keys;
			for (const auto& k : t.second)
			{
				if (!keys.empty() && keys.back().frame == k.second.frame)
				{
					keys.back() = k.second;
					++rep.duplicateFrames;
				}
				else
					keys.push_back(k.second);
				if (!k.second.enabled)
					rep.leavesIdentity = true; // "leaves the default": IK switched off somewhere
			}
			rep.firstFrame = keys.front().frame;
			rep.lastFrame = keys.back().frame;
			NameMatch match = NameMatch::None;
			const int bone = bones20.Resolve(t.first, match);
			rep.match = match;
			if (bone < 0 || !rig.bones[static_cast<std::size_t>(bone)].IsIk() || has[static_cast<std::size_t>(bone)])
			{
				if (bone >= 0 && !rig.bones[static_cast<std::size_t>(bone)].IsIk())
					rep.note = "names a bone that is not an IK bone";
				rep.target = -1;
				b.m_ikReports.push_back(rep);
				continue;
			}
			has[static_cast<std::size_t>(bone)] = 1;
			rep.target = bone;
			b.m_ik.emplace_back(bone, std::move(keys));
			b.m_ikReports.push_back(rep);
		}
	}
	return b;
}

void MotionBinding::Evaluate(double frame, PoseInput& in) const
{
	if (frame < 0.0)
		frame = 0.0;
	in.boneTranslation.assign(m_boneCount, DVec3());
	in.boneRotation.assign(m_boneCount, DQuat());
	in.morphWeight.assign(m_morphCount, 0.0);
	in.ikEnabled.assign(m_boneCount, 1);

	for (const auto& track : m_bones)
	{
		const std::vector<BoneKey>& keys = track.second;
		// first key with frame > t
		const auto it = std::upper_bound(keys.begin(), keys.end(), frame, [](double t, const BoneKey& k) { return t < static_cast<double>(k.frame); });
		DVec3      t;
		DQuat      q;
		if (it == keys.end())
		{
			t = keys.back().translation;
			q = keys.back().rotation;
		}
		else if (it == keys.begin())
		{
			t = it->translation;
			q = it->rotation;
		}
		else
		{
			const BoneKey& k0 = *(it - 1);
			const BoneKey& k1 = *it;
			const double   x = (frame - k0.frame) / static_cast<double>(k1.frame - k0.frame);
			// the curves of this segment are stored on the later key (k1).
			const double fx = k1.curve[0].Evaluate(x), fy = k1.curve[1].Evaluate(x), fz = k1.curve[2].Evaluate(x), fr = k1.curve[3].Evaluate(x);
			t = DVec3(k0.translation.x + (k1.translation.x - k0.translation.x) * fx, k0.translation.y + (k1.translation.y - k0.translation.y) * fy,
			          k0.translation.z + (k1.translation.z - k0.translation.z) * fz);
			q = Slerp(k0.rotation, k1.rotation, fr);
		}
		in.boneTranslation[static_cast<std::size_t>(track.first)] = t;
		in.boneRotation[static_cast<std::size_t>(track.first)] = q;
	}
	for (const auto& track : m_morphs)
	{
		const std::vector<MorphKey>& keys = track.second;
		const auto it = std::upper_bound(keys.begin(), keys.end(), frame, [](double t, const MorphKey& k) { return t < static_cast<double>(k.frame); });
		double     w;
		if (it == keys.end())
			w = keys.back().weight;
		else if (it == keys.begin())
			w = it->weight;
		else
		{
			const MorphKey& k0 = *(it - 1);
			const MorphKey& k1 = *it;
			const double    x = (frame - k0.frame) / static_cast<double>(k1.frame - k0.frame);
			w = static_cast<double>(k0.weight) + (static_cast<double>(k1.weight) - static_cast<double>(k0.weight)) * x;
		}
		in.morphWeight[static_cast<std::size_t>(track.first)] = w;
	}
	for (const auto& track : m_ik)
	{
		const std::vector<IkKey>& keys = track.second;
		const auto it = std::upper_bound(keys.begin(), keys.end(), frame, [](double t, const IkKey& k) { return t < static_cast<double>(k.frame); });
		const bool enabled = (it == keys.begin()) ? keys.front().enabled : (it - 1)->enabled;
		in.ikEnabled[static_cast<std::size_t>(track.first)] = enabled ? 1 : 0;
	}
}

} // namespace mmd
