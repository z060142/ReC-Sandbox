// Copyright 2026 ReC Sandbox. Scene-referred pipeline, stage S6 (SceneReferredSpec.md).

#pragma once

#include "Common/GraphicsPipeline.h"
#include "Common/UtilityPasses.h"
#include "Common/Textures/Image/ExrImage.h"

#include <CryThreading/IJobManager.h>
// The shared definition of the display chain's two 1D curves. The plugin bakes them into the LUT
// texture with this header; the master curve's .cube sidecar below is evaluated with the same one,
// so there is exactly one answer to what the curve between two knots is.
#include <CryRenderer/SceneReferredCurves.h>

class CTexture;

//! What the exported frame holds.
enum ESceneReferredExportTap
{
	//! The graded, pre-ODT value, taken off SV_Target1 of HDRFinalPass: post white balance, post
	//! CDL, post LMT, post bloom/shafts/vignette composite, and back in linear ACEScg. This is the
	//! ACCEPTANCE instrument - the only tap for which "apply the same ODT elsewhere and compare"
	//! is a test of the output transform rather than of every operator in front of it.
	eSceneReferredExportTap_Graded = 0,

	//! $HDRTarget as it enters the tone map: exposed, converted to ACEScg, ungraded, unvignetted,
	//! un-composited. The camera NEGATIVE - what a cinematographer actually takes into a DI suite.
	//! A different artefact from the graded tap, not a variant of it.
	eSceneReferredExportTap_Negative = 1,
};

//! The colour the file claims to be.
enum ESceneReferredExportEncoding
{
	//! ACES2065-1: AP0 primaries, ST 2065-4 container. The AP1 -> AP0 matrix runs on the CPU
	//! during the de-interleave. Default, because an untagged EXR in an ACES project is ASSUMED to
	//! be ACES2065-1 - the user does nothing and the file is read correctly.
	eSceneReferredExportEncoding_ACES2065 = 0,

	//! ACEScg: AP1, the buffer byte for byte, `chromaticities` only and NEVER the container flag -
	//! the flag is a conformance claim about AP0 data and would be a false one here.
	eSceneReferredExportEncoding_ACEScg = 1,
};

//! Everything about one captured frame that is not its pixels. Sampled on the render thread at
//! issue time and carried to the writer job with the pixels, because by the time the job runs the
//! camera has moved on.
struct SSceneReferredExportMetadata
{
	SSceneReferredExportMetadata()
		: focalLength(0.0f), tStop(0.0f), iso(0.0f), shutterAngle(0.0f), shutterTime(0.0f)
		, nd(0.0f), whiteBalanceK(0.0f), whiteBalanceTint(0.0f), ev100(0.0f), exposureScale(1.0f)
		, frameIndex(0), renderFrameId(0), engineTime(0.0f), fps(0.0f), subFrames(1)
	{}

	string cameraName;
	string lensName;
	string odtName;
	string lmtName;

	//! The EFFECTIVE ASC CDL - what the tone map really evaluated for this frame, not what the
	//! camera was asked for: Bypass Grade folded in (a bypassed frame carries the identity,
	//! because that is what is in the picture) and the renderer's own slope/power floors applied,
	//! so that the numbers in the header and in the .cdl sidecar are the numbers the shader used.
	Vec3   cdlSlope = Vec3(1.0f, 1.0f, 1.0f);
	Vec3   cdlOffset = Vec3(0.0f, 0.0f, 0.0f);
	Vec3   cdlPower = Vec3(1.0f, 1.0f, 1.0f);
	float  cdlSaturation = 1.0f;
	bool   bCdlBypassed = false;

	//! The same numbers as one line, ASC order and ASC names, for the `rec/cdl` attribute.
	string cdl;

	//! The two 1D curves of S10 item 3b, exactly as the camera published them: the master curve's
	//! five knot offsets IN STOPS and the five Sat vs Sat multipliers. Zeroed to the neutral when
	//! Bypass Grade was on, for the same reason the CDL is - the file has to describe the picture
	//! that was rendered, not the numbers that were typed.
	float  curveMasterStops[SceneReferredCurves::kKnotCount] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	float  curveSatMult[SceneReferredCurves::kKnotCount] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
	bool   bCurveMaster = false;
	bool   bCurveSat = false;

	//! Both curves as one line, for the `rec/curves` attribute. Empty when neither is in the frame.
	string curves;

	float  focalLength;
	float  tStop;
	float  iso;
	float  shutterAngle;
	float  shutterTime;
	float  nd;
	float  whiteBalanceK;
	float  whiteBalanceTint;
	float  ev100;
	float  exposureScale;

	int    frameIndex;
	int    renderFrameId;
	float  engineTime;
	float  fps;

	//! How many renders were averaged into the file. 1 = an ordinary single render.
	int    subFrames;

	//! The renders were taken through different points of the aperture.
	bool   pupilSampling = false;
};

//! The capture. One at a time, global, and owned by whichever graphics pipeline's tone map runs
//! first while it is armed - the editor runs more than one pipeline and a capture that hopped
//! between them would silently interleave two views into one sequence.
//!
//! Deliberately NOT part of the stock capture path: `capture_frames`, `RT_ReadTexture`,
//! `SCaptureFormatInfo` and `ICaptureFrameListener` are untouched, so the byte-identity harness
//! that reads TGA out of exactly that code stays valid (research/s6-capture-path.md section 8).
class CSceneReferredExport
{
public:
	static CSceneReferredExport& Get();

	//! Ring depth. Two would mostly work; three is what makes "frame N+1's copy is never waiting on
	//! frame N's map" true at a frame rate that varies (SceneDepth.cpp uses a ring for the same
	//! reason). The cost is one more full-res RGBA16F staging surface while armed, and nothing at
	//! all while idle - the targets are created on arm and released on disarm.
	static const int kRingSize = 3;

	//! Arm a sequence. Returns false and logs if one is already running.
	bool StartSequence(const char* szFolder, const char* szPrefix);
	//! Arm exactly one frame. Unlike a sequence, the numbering CONTINUES across calls: single
	//! frames are taken one at a time all session long and every one of them landing on
	//! frame.000000.exr makes the command useless for the thing it exists for.
	bool RequestSingleFrame(const char* szFolder, const char* szPrefix);
	//! Disarm. Drains the writer jobs and releases the ring. Safe when nothing is armed.
	void Stop(const char* szReason);

	bool IsArmed() const     { return m_state != eState_Idle; }
	//! True only while a graded-tap capture is armed: the one condition under which HDRFinalPass
	//! grows its second render target.
	bool WantsGradedTap() const;

	// ---- render thread, driven by CToneMappingStage ----

	//! Consume anything the GPU has finished, then hand back the ring slot this frame should be
	//! written into (nullptr when nothing is armed, the pipeline is not the owner, or the ring is
	//! saturated). Creates the ring on first use.
	CTexture* BeginFrame(CGraphicsPipeline& pipeline, int width, int height);

	//! The copy is done (MRT write, or the negative's blit): issue the fence-carrying download.
	void EndFrame();

	//! Shut everything down - called when the pipeline that owns the capture goes away.
	void Shutdown();

	// ---- sub-frame accumulation (MotionBlurDofSpec.md P4) ----
	//
	// With r_SceneReferredExportSubFrames N > 1 one output frame of a sequence is N renders,
	// spread over the time the shutter is open and averaged ahead of the half resolution
	// downsample, so that bloom, the glare family, the tone map and the tap above all run once, on
	// the average. The main thread owns the time. One output frame is a cycle of renders: one
	// after a LONG step that skips the closed part of the shutter, then a few run-in renders and
	// the N that are summed, all a step of shutter / N apart. Only the last N are summed, because
	// not everything on screen moves with the step of the frame it is drawn in - a physics body
	// is drawn one frame behind - and the long step has to be out of every object's history
	// before the sum starts. The render thread is told which render it is on and does the sum.

	//! True while a sequence with more than one render per output frame is armed.
	bool IsSubFrameCapture() const { return m_state == eState_Sequence && m_subFrames > 1; }

	//! MAIN THREAD, from CRenderer::SyncMainWithRender(), where the render thread is parked. Checks
	//! the step the frame just submitted was simulated with against the plan, sets t_FixedStep for
	//! the next frame, and publishes the step the render thread is about to render.
	void SyncSubFrames();

	//! What the owner pipeline does with the frame it is rendering.
	struct SSubFrameStep
	{
		CTexture* pAccum = nullptr;  //!< the fp32 sum
		float     fWeight = 0.0f;    //!< this render's share: its time step over shutter, about 1 / N
		float     fResolve = 1.0f;   //!< 1 / (the weights of all N), for the copy back
		//! A pupil capture: the sum carries its own weight in alpha and is divided by it. xy = this
		//! render's point of the pupil, z = cat-eye offset at the frame corner, w = barrel radius.
		bool      bPupil = false;
		Vec4      vPupil = Vec4(0.0f, 0.0f, 0.0f, 1e6f);
		bool      bFirst = false;    //!< step 0: overwrite the sum instead of adding to it
		bool      bResolve = false;  //!< step N-1: the average goes back into $HDRTarget
	};

	//! Render thread, once per frame, after motion blur. False when this frame adds nothing.
	bool BeginSubFrame(CGraphicsPipeline& pipeline, int width, int height, SSubFrameStep& out);

	//! Render thread. The sub-pixel offset of the render in progress, in pixels, -0.5..0.5. The
	//! same N offsets every output frame, so the anti-aliasing converges inside a frame and does
	//! not flicker between frames.
	bool GetSubFrameJitter(const CGraphicsPipeline& pipeline, Vec2& vSample) const;

	//! Render thread. The step in progress, 0..N-1, for anything that wants a phase which advances
	//! inside an output frame and repeats in the next (the lens model's tap rotation). -1 when no
	//! sub-frame is being rendered.
	int  GetSubFramePhase() const { return IsSubFrameCapture() ? m_rtSubStep : -1; }

	//! Render thread. Motion blur's exposure over time step ratio for the render in progress: each
	//! render only has to cover the gap to its neighbour, shutter / N, which is the step every
	//! summed render and the ones just before it were simulated with - so the ratio is 1, and it
	//! is given here because the timer cannot be trusted with it: read from the render thread it
	//! is already one frame on.
	bool GetSubFrameMotionScale(float& fScale) const
	{
		if (!IsSubFrameCapture() || m_fRtSubMotionScale <= 0.0f)
			return false;
		fScale = m_fRtSubMotionScale;
		return true;
	}

	// ---- pupil sampling (MotionBlurDofSpec.md 7.4) ----
	//
	// With r_SceneReferredExportPupil the N renders of an output frame also differ in where on
	// the aperture they are taken from. The camera is moved inside the lens opening and given an
	// off-centre frustum that keeps the focus plane where it was - the pair the stereo renderer
	// uses for an eye, so everything that draws already understands it. The depth of field stage
	// says what the lens is (render thread), the sync turns that into the next render's point
	// (main thread, render thread parked), and the render view applies it to the camera it is
	// handed for that render - and to the previous frame's camera too, so that the motion vectors
	// compare two moments through the SAME point of the lens and carry no parallax.

	//! What the depth of field stage knows about the lens.
	struct SLensPupil
	{
		//! Radius of the blur of a point at infinity, in units of half the picture width.
		float fInfinityRadius = 0.0f;
		float fFocusDistance = 0.0f;  //!< metres
		float fSqueeze = 1.0f;        //!< anamorphic: the blur is this much narrower than tall
		float fCatEyeOffset = 0.0f;   //!< barrel centre offset at the frame corner, pupil radii
		float fBarrel = 1e6f;         //!< barrel radius, pupil radii
	};

	//! True while a capture that samples the pupil is armed.
	bool IsPupilCapture() const { return IsSubFrameCapture() && m_bPupil; }

	//! Render thread, depth of field stage. How many points of the pupil the capture wants from
	//! this pipeline every frame; 0 when it wants none.
	int  GetPupilPointCount(const CGraphicsPipeline& pipeline) const;

	//! Render thread, depth of field stage, every frame the lens model runs: the lens and N points
	//! spread evenly over its opening, in pupil radii, x to the right and y DOWN the picture (the
	//! space of the gather taps), before the anamorphic squeeze.
	void PublishLensPupil(const SLensPupil& lens, const Vec2* pPoints, int nPoints);

	//! Render thread. What the render in progress was taken through.
	struct SPupilRender
	{
		float fResidual = 1.0f;  //!< scale of the depth of field this render still needs
	};
	bool GetPupilRender(const CGraphicsPipeline& pipeline, SPupilRender& out) const;

	//! Render thread. True once per capture, for the one line that says which lens flaws a pupil
	//! capture leaves out.
	bool ClaimPupilFlawNotice();

	//! MAIN THREAD, from CRenderView when it is handed the camera of a frame (and the previous
	//! frame's): move it to the point of the pupil the frame being filled is taken through.
	void ApplyPupilSample(const CGraphicsPipeline* pPipeline, CCamera& cam) const;

private:
	CSceneReferredExport();

	enum EState
	{
		eState_Idle = 0,
		eState_Sequence,
		eState_SingleFrame,
	};

	struct SRingSlot
	{
		SRingSlot() : bIssued(false), fIssueTime(0.0f) {}

		_smart_ptr<CTexture>         pTex;
		bool                         bIssued;
		float                        fIssueTime;
		SSceneReferredExportMetadata metadata;
		string                       path;

		//! Where this frame's ASC .cdl sidecar goes, and the id it carries - EMPTY on every frame
		//! but the first of a capture. One CDL describes one grade and a take has one name, so the
		//! sidecar is written once per capture, from the first frame that actually came back (the
		//! first moment the numbers are known to belong to a file that exists).
		string                       cdlPath;
		string                       cdlId;

		//! Where this capture's two curve sidecars go - the master curve as a Resolve 1D .cube and
		//! both curves' control points as text. Empty on every frame but the first of a capture,
		//! and empty for the whole capture when neither curve is doing anything: unlike the .cdl,
		//! an absent curve file is not ambiguous, because the .cdl beside it always dates the take.
		string                       curveCubePath;
		string                       curveTextPath;

		//! One writer job per ring slot, so the ring bounds the queue by construction. If a slot's
		//! job is still running when the ring comes round to it, the disk is not keeping up and the
		//! capture STOPS and says so - it never drops a frame, because a hole in a sequence is
		//! invisible until someone tries to conform it.
		JobManager::SJobState        jobState;
	};

	void ReleaseRing();
	void ConsumeCompleted();
	bool ConsumeSlot(SRingSlot& slot);
	void GatherMetadata(SSceneReferredExportMetadata& out) const;
	void SetFixedStep(bool bEnable);
	//! The checks both BeginFrame and BeginSubFrame make before a pipeline may touch the capture:
	//! it can run the scene-referred path, it is (or becomes) the owner, and the resolution has not
	//! changed under the capture.
	bool ClaimFrame(CGraphicsPipeline& pipeline, int width, int height);
	//! Main thread. Reads the shutter and the frame time and fixes the two step lengths.
	bool LatchSubFrames();
	//! Main thread. Moves the ideal schedule on by the step of a cycle position and sets
	//! t_FixedStep to that step, rounded to the physics time grid.
	void PlanSubFrameStep(int nPos);
	float SubFrameStepLength(int nPos) const;
	void ResetSubFrames();
	//! Arm the one-per-capture sidecars - the .cdl and the two curve files. Called from both
	//! arming paths.
	void ArmCdlSidecar();

	//! The first index for which <folder>/<prefix>.%06d.exr does not exist on disk, searched from
	//! nStartAt upwards. The session counter is only a HINT into this: files deleted between two
	//! captures should be reused, and files left over from a previous session must not be
	//! overwritten, and neither is knowable from a counter alone.
	static int FirstFreeIndex(const string& folder, const string& prefix, int nStartAt);

	EState                m_state;

	//! Tap and encoding are LATCHED on arm, not read per frame. Changing either half way through a
	//! sequence would leave a folder of files that look alike and mean different things, and the
	//! only clue would be the attributes - which are written at readback time, one to two frames
	//! after the pixels were produced.
	int                   m_tap;
	int                   m_encoding;

	string                m_folder;
	string                m_prefix;
	int                   m_frameIndex;
	int                   m_nextSlot;

	//! Where the NEXT single frame should start looking for a free number, and the folder/prefix
	//! that number belongs to. Session-lifetime (this is a function-local static singleton), reset
	//! to 0 whenever the destination changes, and only ever a starting point for the disk scan.
	string                m_singleFrameKey;
	int                   m_singleFrameNext = 0;

	//! The .cdl sidecar, one per capture: armed on Start/Request, cleared by the first frame that
	//! claims it. `m_cdlSidecarText` is what that frame wrote, kept only so that a LATER frame
	//! whose grade has moved (a TrackView-animated grade, which one CDL cannot represent) can be
	//! named once in a warning instead of silently disagreeing with the file.
	bool                  m_bCdlSidecarPending = false;
	bool                  m_bCdlDriftWarned = false;
	string                m_cdlSidecarText;

	//! The curve sidecars, armed and claimed the same way. Separate from the CDL's flag because the
	//! two are gated by different cvars AND because the curve files are only written when a curve
	//! is doing something - a capture whose curves are neutral must not consume the claim and then
	//! write nothing, or a later frame could not write them either.
	bool                  m_bCurveSidecarPending = false;
	int                   m_width;
	int                   m_height;
	const void*           m_pOwner;

	SRingSlot             m_ring[kRingSize];

	//! t_FixedStep, the lens-model jitter phase and the TAA projection jitter pattern, saved on
	//! arm and put back on disarm. Nothing else locks frame time outside the editor's CryMovie
	//! path, so a sequence captured in game mode has no cadence at all unless the capture sets
	//! it itself.
	bool                  m_bTimeStepOverridden;
	float                 m_fSavedFixedStep;
	float                 m_fSavedJitter;
	int                   m_nSavedTAAPattern;

	// ---- sub-frames ----

	//! N, latched on arm. 1 on every path that existed before sub-frames did.
	int                   m_subFrames = 1;

	//! Main thread. The step lengths in seconds, fixed by LatchSubFrames() on the first sync after
	//! arming (the shutter comes off the post effect bus, which the arming console command must
	//! not read while the render thread runs).
	bool                  m_bSubLatched = false;
	float                 m_fSubStep = 0.0f;      //!< shutter / N
	float                 m_fSubLongStep = 0.0f;  //!< frame - (N + run-in) * shutter / N
	float                 m_fSubWarmStep = 0.0f;
	//! Renders between the long step's own and the first summed one. 2 when the closed part of
	//! the shutter has room for them, fewer when it has not.
	int                   m_subRunIn = 0;
	//! Renders per output frame: 1 + run-in + N. Just N when the shutter is open for the whole
	//! frame - then there is no long step and every render is summed.
	int                   m_subCycle = 0;
	bool                  m_bSubOpenShutter = false;
	//! The position in the cycle planned for the frame t_FixedStep is currently set for. Negative
	//! while warming up: a few frames before the first cycle, so that it does not start on a frame
	//! that was simulated with whatever step was there before the capture. Their length is chosen
	//! so that the first exposure starts exactly one frame after the schedule was fixed, for every
	//! N - which is what lets a 16 render take be laid over a 128 render one.
	int                   m_subSchedNext = 0;
	int                   m_subOffPlan = 0;
	int                   m_subWarmup = 0;        //!< frames of warm-up, at most kSubFrameWarmup
	//! The physics world rounds every step to a multiple of p_time_granularity (0.1 ms), so a
	//! step of 0.156 ms is simulated as 0.2 and a body falls 28% too fast for as long as the
	//! shutter is open. Every step handed to the timer is therefore a whole number of granules:
	//! the ideal schedule runs in m_subIdealTime and each step is the distance to the nearest
	//! granule, so the error never accumulates and a take is exactly frames / fps long.
	float                 m_fSubGranule = 0.0f;
	double                m_subIdealTime = 0.0;
	int64                 m_subGranules = 0;
	//! Where the long step of the cycle in progress ended, in granules: the origin its short
	//! steps are rounded from, so that their lengths are the same in every output frame.
	int64                 m_subCycleBase = 0;
	float                 m_fSubPlannedStep = 0.0f;  //!< what t_FixedStep is set to right now
	bool                  m_bSmoothingOverridden = false;
	int                   m_nSavedSmoothing = 1;
	//! sys_physics_enable_MT, held at 0: physics is stepped by the main thread, inside the frame
	//! and with exactly the frame's step. The physics thread cannot be used here. It finishes a
	//! step whenever it gets to it, which at a few thousand renders a second is several frames
	//! late and never the same number twice; and when a step takes longer to compute than the
	//! time it stands for - any step of a fraction of a millisecond in a level with real physics
	//! in it - it decides it is overloaded and takes a step of 20 ms instead, which throws every
	//! body a whole frame forward in the middle of an exposure.
	bool                  m_bPhysSyncOverridden = false;
	int                   m_nSavedPhysSync = 0;

	//! Written by the main thread inside the sync, read by the render thread until the next one.
	int                   m_rtSubStep = -1;
	float                 m_fRtSubWeight = 0.0f;
	float                 m_fRtSubMotionScale = 0.0f;

	//! Render thread. How many steps of the current output frame are in the sum, so that an
	//! average is only ever written back when all N of them are; and whether the frame in progress
	//! is the one that carries the average (the only one the tap writes).
	int                   m_subAccumulated = 0;
	float                 m_fSubWeightSum = 0.0f;
	bool                  m_bSubResolveFrame = false;
	_smart_ptr<CTexture>  m_pTexSubFrames;

	// ---- pupil sampling ----

	//! One render's point of the pupil, with the lens as it was when the point was chosen.
	struct SPupilSample
	{
		bool       bActive = false;
		Vec2       vPoint = Vec2(0.0f, 0.0f);  //!< pupil radii, gather tap space, already pulled in by the residual
		//! The same point before it was pulled in: the place on the whole opening the render stands
		//! for, which is what the barrel clip has to be asked about - or the rim of the opening,
		//! the part a barrel hides first, would never be reached by any point.
		Vec2       vPointOnPupil = Vec2(0.0f, 0.0f);
		float      fResidual = 1.0f;
		SLensPupil lens;
	};
	SPupilSample PlanPupilSample(int nSummed);

	bool                  m_bPupil = false;        //!< latched on arm
	std::vector<uint16>   m_pupilOrder;            //!< which point render i takes: a fixed shuffle
	bool                  m_bPupilStateLogged = false;
	bool                  m_bPupilFlawNotice = false;
	//! Written by the render thread while it renders, read by the main thread inside the sync.
	SLensPupil            m_rtLens;
	std::vector<Vec2>     m_rtLensPoints;
	bool                  m_bRtLensFresh = false;
	//! Main thread: what the frame being filled is taken through.
	SPupilSample          m_mainPupil;
	//! Written inside the sync, read by the render thread: what the frame it renders was taken
	//! through.
	SPupilSample          m_rtPupil;
};

//! The job payload. Owns its pixels; the job frees it.
struct SSceneReferredExportJob
{
	std::vector<CryHalf>         pixels;      //!< interleaved RGBA, packed (already de-pitched)
	int                          width = 0;
	int                          height = 0;
	string                       path;
	SExrWriteDesc                desc;
	std::vector<SExrAttribute>   attributes;
};
