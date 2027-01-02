// MmdCore - VMD tracks bound to a model rig and evaluated at any (also fractional) frame.
//
// Evaluation follows MMD: per key pair, every position axis and the rotation have their own cubic
// bezier (control points byte/127, x solved for the frame fraction, y used as the blend factor). The
// curve of the segment from key N-1 to key N is the one stored on key N (MMD's convention; saba reads
// it from key N-1, we do not). Rotation is slerped (exact, shortest arc) on the warped factor; morph
// weights are linear; IK enable states are stepped. Before the first / after the last key the key
// value holds. Duplicate frames on one track: the key that appears last in the file wins.
#pragma once

#include "Diagnostics.h"
#include "PoseMath.h"
#include "Rig.h"
#include "Vmd.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mmd
{

//! MMD interpolation curve from (0,0) to (1,1) with control points (x1,y1), (x2,y2) in [0,1].
struct BezierCurve
{
	double x1 = 20.0 / 127.0, y1 = 20.0 / 127.0, x2 = 107.0 / 127.0, y2 = 107.0 / 127.0;

	static BezierCurve FromBytes(std::uint8_t x1, std::uint8_t y1, std::uint8_t x2, std::uint8_t y2);
	double X(double t) const;
	double Y(double t) const;
	//! Parameter t in [0,1] with X(t) = x (X is monotonic because x1, x2 are in [0,1]).
	double SolveT(double x) const;
	//! The blend factor for a time fraction x in [0,1]: Y(SolveT(x)). A curve with x1 == y1 and
	//! x2 == y2 (MMD's linear default 20/20/107/107) has X(t) == Y(t), so the factor is x itself.
	double Evaluate(double x) const
	{
		if (IsLinear())
			return x < 0.0 ? 0.0 : (x > 1.0 ? 1.0 : x);
		return Y(SolveT(x));
	}
	bool   IsLinear() const { return x1 == y1 && x2 == y2; }
};

struct BoneKey
{
	int         frame = 0;
	DVec3       translation;
	DQuat       rotation;   //!< normalised
	BezierCurve curve[4];   //!< x, y, z translation, rotation: curves of the segment that ENDS at this key
};

struct MorphKey
{
	int   frame = 0;
	float weight = 0.0f;
};

struct IkKey
{
	int  frame = 0;
	bool enabled = true;
};

//! How a VMD name was resolved against the model.
enum class NameMatch
{
	Exact,      //!< identical UTF-8
	Truncated,  //!< identical after cutting the model name to the VMD field size
	Normalized, //!< identical after NormalizeMmdName (half/full width, ＩＫ/IK)
	None,
	Ambiguous,  //!< normalised name fits several model names: never guessed
};
const char* NameMatchName(NameMatch m);

struct TrackReport
{
	std::string name;          //!< VMD name
	int         target = -1;   //!< bone / morph / IK bone index in the rig, -1 if skipped
	NameMatch   match = NameMatch::None;
	std::size_t keys = 0;      //!< keys in the file (before de-duplication)
	std::size_t duplicateFrames = 0; //!< keys dropped because a later key has the same frame
	int         firstFrame = 0, lastFrame = 0;
	bool        leavesIdentity = false; //!< bone: some key has a translation or rotation; morph: some weight != 0
	std::string note;          //!< e.g. "physics-driven bone: keys overridden", "morph type uv: not baked"
};

//! Animation input for one frame, in PMX order.
struct PoseInput
{
	std::vector<DVec3> boneTranslation; //!< VMD translation (bind offset not included)
	std::vector<DQuat> boneRotation;
	std::vector<double> morphWeight;     //!< VMD weight per model morph (0 without a track)
	std::vector<char>   ikEnabled;       //!< per bone; meaningful for IK bones (1 without a key)
};

class MotionBinding
{
public:
	//! Resolves every VMD track to a rig bone / morph / IK bone. Never fails on unmatched names (they
	//! are reported); fails only on data that cannot be evaluated.
	static Expected<MotionBinding> Bind(const VmdMotion& motion, const MmdRig& rig, IConvertListener* listener);

	//! Last frame of the body motion (bone, morph and IK keys of the whole file, matched or not).
	int LastFrame() const { return m_lastFrame; }

	//! Fills input for the given frame. frame may be fractional; negative frames clamp to 0.
	void Evaluate(double frame, PoseInput& input) const;

	std::size_t BoneCount() const  { return m_boneCount; }
	std::size_t MorphCount() const { return m_morphCount; }

	const std::vector<TrackReport>& BoneTracks() const  { return m_boneReports; }
	const std::vector<TrackReport>& MorphTracks() const { return m_morphReports; }
	const std::vector<TrackReport>& IkTracks() const    { return m_ikReports; }
	//! Per IK bone with keys: the stepped enable timeline (sorted, de-duplicated).
	const std::vector<std::pair<int, std::vector<IkKey>>>& IkTimelines() const { return m_ik; }
	//! Per morph with a track.
	bool MorphHasTrack(int morph) const;
	//! Bones without the PMX "movable" flag that still get translation keys (applied, as decided for
	//! MMD's editor would not create them): (bone, max |t|).
	const std::vector<std::pair<int, double>>& TranslationsOnFixedBones() const { return m_fixedTranslations; }
	//! Fixed-axis bones whose rotation keys leave the axis (applied as stored, not projected):
	//! (bone, max off-axis angle in degrees).
	const std::vector<std::pair<int, double>>& OffAxisRotations() const { return m_offAxis; }
	//! Keys whose quaternion was not unit length (normalised on load).
	std::size_t NonUnitRotationKeys() const { return m_nonUnitRotations; }

private:
	std::size_t m_boneCount = 0, m_morphCount = 0;
	int         m_lastFrame = 0;
	std::vector<std::pair<int, std::vector<BoneKey>>>  m_bones;  //!< (bone, keys)
	std::vector<std::pair<int, std::vector<MorphKey>>> m_morphs; //!< (morph, keys)
	std::vector<std::pair<int, std::vector<IkKey>>>    m_ik;     //!< (IK bone, keys)
	std::vector<TrackReport> m_boneReports, m_morphReports, m_ikReports;
	std::vector<std::pair<int, double>> m_fixedTranslations, m_offAxis;
	std::size_t m_nonUnitRotations = 0;
};

//! Name resolution shared by bones, morphs and IK names (exposed for tests).
class NameResolver
{
public:
	NameResolver(const std::vector<std::string>& modelNames, std::size_t vmdFieldSize);
	//! Returns the model index or -1; match receives how it was found.
	int Resolve(const std::string& vmdName, NameMatch& match) const;

private:
	std::vector<std::string> m_names, m_truncated, m_normalized, m_truncatedNormalized;
};

} // namespace mmd
