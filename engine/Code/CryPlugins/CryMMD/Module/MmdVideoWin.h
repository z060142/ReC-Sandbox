// CryMMD runtime plugin - the Windows video layer of "record a dance to a video file".
//
// Encoding uses only what Windows ships: Media Foundation's Sink Writer (H.264 video + AAC audio in an MP4 container) and WIC
// (PNG files of the image-sequence fallback and of frames read back from a finished MP4). No third-party code or tool.
// Like MmdAudioWin.cpp this file includes nothing of the engine and is compiled without the precompiled header; plain std types
// cross the boundary.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace CryMMD
{
namespace VideoWin
{

struct SWriterSettings
{
	int width = 1920;           //!< even
	int height = 1080;          //!< even
	int fps = 60;
	int videoKbps = 0;          //!< 0 = chosen from size and rate (about 0.13 bit per pixel and frame)
	int audioRate = 0;          //!< 0 = no audio stream; else 44100 or 48000 (the AAC encoder takes no other)
	int audioChannels = 2;      //!< 1 or 2
};

//! An MP4 file being written. Frames go to a worker thread (its own COM apartment) that feeds the Sink Writer, so the caller does
//! not wait for the encoder unless the queue is full. The file is written under a temporary name (<name>.part.mp4) and renamed
//! when Finish succeeds; Abort (or the destructor without Finish) deletes it - a cancelled or failed recording leaves no file.
class CMp4Writer
{
public:
	static std::unique_ptr<CMp4Writer> Create(const char* utf8Path, const SWriterSettings& s, std::string& error);
	~CMp4Writer();

	//! One video frame, `rgba` = width x height x 4 bytes, top row first, R G B A order (IRenderer::ReadFrameBuffer RGBA8).
	//! Frame n is shown at n / fps seconds. False after an encoder error (Error()).
	bool AddFrame(const uint8_t* rgba);
	//! Interleaved 16-bit PCM at the writer's audio rate / channels, following the previous call without a gap.
	bool AddAudio(const int16_t* samples, int64_t frames);
	//! Waits for the queue, finalises the container and renames the file. False with the reason.
	bool Finish(std::string& error);
	//! Drops everything and deletes the partial file.
	void Abort();

	int64_t     FramesQueued() const;
	int64_t     FramesWritten() const;
	std::string Error() const;

	struct SImpl;

private:
	CMp4Writer() = default;
	std::unique_ptr<SImpl> m_p;
};

//! Writes an RGBA image (top row first) as PNG through WIC. Any thread.
bool WritePng(const char* utf8Path, const uint8_t* rgba, int width, int height, std::string& error);

//! What is in a media file (read with the Source Reader).
struct SMediaInfo
{
	double      durationS = 0;        //!< container duration
	bool        hasVideo = false, hasAudio = false;
	int         width = 0, height = 0;
	double      fps = 0;              //!< from the stream's frame rate attribute
	int64_t     videoFrames = 0;      //!< counted by reading every video sample (countFrames)
	double      firstVideoS = 0, lastVideoS = 0;
	int         audioRate = 0, audioChannels = 0;
	double      firstAudioS = 0;
	std::string videoSubtype, audioSubtype;
};

//! Probes `utf8Path`; with `countFrames` every video sample is read (frame count, first / last time stamp).
bool ProbeMedia(const char* utf8Path, bool countFrames, SMediaInfo& out, std::string& error);

//! Decodes the video frames at the given indices (0-based, ascending) of `utf8Path` and writes each as
//! <outPrefix>_<index>.png. Returns how many were written.
int ExtractFrames(const char* utf8Path, const std::vector<int64_t>& indices, const char* outPrefix, std::string& error);

//! Decodes the whole audio stream of `utf8Path` to 16-bit PCM (for the sync check of a recording).
bool DecodeAudioStream(const char* utf8Path, int& rate, int& channels, std::vector<int16_t>& samples, std::string& error);

} // namespace VideoWin
} // namespace CryMMD
