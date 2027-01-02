// CryMMD runtime plugin - Windows video layer, see MmdVideoWin.h. No engine headers, no precompiled header (Module/CMakeLists.txt).
#ifndef _WIN32_WINNT
	#define _WIN32_WINNT 0x0A00
#endif
#ifndef NOMINMAX
	#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <wincodec.h>
#include <propvarutil.h>

#include "MmdVideoWin.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "propsys.lib")

namespace CryMMD
{
namespace VideoWin
{
namespace
{

template<typename T> void SafeRelease(T*& p)
{
	if (p)
	{
		p->Release();
		p = nullptr;
	}
}

std::string HrText(const char* what, HRESULT hr)
{
	char b[200];
	std::snprintf(b, sizeof(b), "%s failed (hr 0x%08lx)", what, static_cast<unsigned long>(hr));
	return b;
}

std::wstring Wide(const char* utf8)
{
	if (!utf8 || !*utf8)
		return std::wstring();
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
	std::wstring w(n > 0 ? size_t(n - 1) : 0, L'\0');
	if (n > 1)
		MultiByteToWideChar(CP_UTF8, 0, utf8, -1, &w[0], n);
	return w;
}

std::string GuidName(const GUID& g)
{
	if (g == MFVideoFormat_H264) return "H264";
	if (g == MFVideoFormat_RGB32) return "RGB32";
	if (g == MFVideoFormat_NV12) return "NV12";
	if (g == MFAudioFormat_AAC) return "AAC";
	if (g == MFAudioFormat_PCM) return "PCM";
	if (g == MFAudioFormat_MP3) return "MP3";
	char b[64];
	std::snprintf(b, sizeof(b), "%08lx", static_cast<unsigned long>(g.Data1));
	return b;
}

//! COM + Media Foundation for the calling thread's scope.
struct SMfScope
{
	HRESULT hrCo = E_FAIL, hrMf = E_FAIL;
	SMfScope()
	{
		hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		hrMf = MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
	}
	~SMfScope()
	{
		if (SUCCEEDED(hrMf))
			MFShutdown();
		if (SUCCEEDED(hrCo))
			CoUninitialize();
	}
};

int64_t FrameTime100ns(int64_t n, int fps)
{
	// whole 100-ns units, rounded: frame n starts at n / fps s (60 fps: 166666.67 -> 0, 166667, 333333, 500000, ...)
	return (n * 10000000ll + fps / 2) / fps;
}

bool WritePngRaw(const wchar_t* path, const uint8_t* data, int width, int height, int stride, bool bgra, std::string& error)
{
	const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	IWICImagingFactory*    pFactory = nullptr;
	IWICStream*            pStream = nullptr;
	IWICBitmapEncoder*     pEncoder = nullptr;
	IWICBitmapFrameEncode* pFrame = nullptr;
	bool                   ok = false;
	std::vector<uint8_t>   bgr(size_t(width) * 3 * size_t(height));
	for (int y = 0; y < height; ++y)
	{
		const uint8_t* s = data + int64_t(y) * stride;
		uint8_t*       d = bgr.data() + size_t(y) * width * 3;
		for (int x = 0; x < width; ++x, s += 4, d += 3)
		{
			d[0] = bgra ? s[0] : s[2];
			d[1] = s[1];
			d[2] = bgra ? s[2] : s[0];
		}
	}
	HRESULT hr = S_OK;
	do
	{
		if (FAILED(hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pFactory))))
		{
			error = HrText("WIC factory", hr);
			break;
		}
		if (FAILED(hr = pFactory->CreateStream(&pStream)) || FAILED(hr = pStream->InitializeFromFilename(path, GENERIC_WRITE)))
		{
			error = HrText("WIC stream (file open)", hr);
			break;
		}
		if (FAILED(hr = pFactory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &pEncoder)) || FAILED(hr = pEncoder->Initialize(pStream, WICBitmapEncoderNoCache)))
		{
			error = HrText("WIC PNG encoder", hr);
			break;
		}
		if (FAILED(hr = pEncoder->CreateNewFrame(&pFrame, nullptr)) || FAILED(hr = pFrame->Initialize(nullptr)) || FAILED(hr = pFrame->SetSize(UINT(width), UINT(height))))
		{
			error = HrText("WIC frame", hr);
			break;
		}
		WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
		if (FAILED(hr = pFrame->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat24bppBGR)
		{
			error = HrText("WIC pixel format", FAILED(hr) ? hr : E_FAIL);
			break;
		}
		if (FAILED(hr = pFrame->WritePixels(UINT(height), UINT(width * 3), UINT(bgr.size()), bgr.data())) || FAILED(hr = pFrame->Commit()) || FAILED(hr = pEncoder->Commit()))
		{
			error = HrText("WIC write", hr);
			break;
		}
		ok = true;
	}
	while (false);
	SafeRelease(pFrame);
	SafeRelease(pEncoder);
	SafeRelease(pStream);
	SafeRelease(pFactory);
	if (SUCCEEDED(hrCo))
		CoUninitialize();
	return ok;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// CMp4Writer

struct CMp4Writer::SImpl
{
	struct SItem
	{
		bool                 video = true;
		bool                 end = false;
		std::vector<uint8_t> bytes;
		int64_t              time = 0, duration = 0;
	};

	SWriterSettings         s;
	std::wstring            finalPath, tempPath;
	std::thread             worker;
	std::mutex              mutex;
	std::condition_variable cv;
	std::deque<SItem>       queue;
	int                     videoQueued = 0;
	std::atomic<bool>       abort { false };
	std::atomic<bool>       failed { false };
	std::atomic<int64_t>    framesQueued { 0 }, framesWritten { 0 };
	int64_t                 audioFrames = 0;
	std::string             error;          //!< guarded by mutex
	bool                    finalized = false;
	bool                    started = false;   //!< the worker reported its setup
	bool                    setupOk = false;
	bool                    done = false;

	void SetError(const std::string& e)
	{
		std::lock_guard<std::mutex> l(mutex);
		if (error.empty())
			error = e;
		failed = true;
		cv.notify_all();
	}

	bool Setup(IMFSinkWriter*& pWriter, DWORD& vs, DWORD& as, bool hardware)
	{
		IMFAttributes* pAttr = nullptr;
		IMFMediaType*  pOut = nullptr;
		IMFMediaType*  pIn = nullptr;
		HRESULT        hr = S_OK;
		std::string    e;
		do
		{
			MFCreateAttributes(&pAttr, 4);
			pAttr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
			pAttr->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
			pAttr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
			if (FAILED(hr = MFCreateSinkWriterFromURL(tempPath.c_str(), nullptr, pAttr, &pWriter)))
			{
				e = HrText("Sink Writer (MFCreateSinkWriterFromURL)", hr);
				break;
			}
			// video: H.264 High, progressive, square pixels
			const int kbps = s.videoKbps > 0 ? s.videoKbps : std::max(2000, int(double(s.width) * s.height * s.fps * 0.13 / 1000.0));
			MFCreateMediaType(&pOut);
			pOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
			pOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
			pOut->SetUINT32(MF_MT_AVG_BITRATE, UINT32(kbps) * 1000u);
			pOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
			pOut->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
			MFSetAttributeSize(pOut, MF_MT_FRAME_SIZE, UINT32(s.width), UINT32(s.height));
			MFSetAttributeRatio(pOut, MF_MT_FRAME_RATE, UINT32(s.fps), 1);
			MFSetAttributeRatio(pOut, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
			if (FAILED(hr = pWriter->AddStream(pOut, &vs)))
			{
				e = HrText("H.264 video stream (AddStream)", hr);
				break;
			}
			SafeRelease(pOut);
			MFCreateMediaType(&pIn);
			pIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
			pIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
			pIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
			pIn->SetUINT32(MF_MT_DEFAULT_STRIDE, UINT32(s.width * 4));   // positive: top row first
			MFSetAttributeSize(pIn, MF_MT_FRAME_SIZE, UINT32(s.width), UINT32(s.height));
			MFSetAttributeRatio(pIn, MF_MT_FRAME_RATE, UINT32(s.fps), 1);
			MFSetAttributeRatio(pIn, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
			if (FAILED(hr = pWriter->SetInputMediaType(vs, pIn, nullptr)))
			{
				e = HrText("video input RGB32 -> H.264 (SetInputMediaType)", hr);
				break;
			}
			SafeRelease(pIn);
			if (s.audioRate > 0)
			{
				const int ch = s.audioChannels == 1 ? 1 : 2;
				MFCreateMediaType(&pOut);
				pOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
				pOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
				pOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
				pOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, UINT32(s.audioRate));
				pOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, UINT32(ch));
				pOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, ch == 2 ? 24000u : 16000u);   // 192 / 128 kbit/s
				if (FAILED(hr = pWriter->AddStream(pOut, &as)))
				{
					e = HrText("AAC audio stream (AddStream)", hr);
					break;
				}
				SafeRelease(pOut);
				MFCreateMediaType(&pIn);
				pIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
				pIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
				pIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
				pIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, UINT32(s.audioRate));
				pIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, UINT32(ch));
				pIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, UINT32(ch * 2));
				pIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, UINT32(s.audioRate * ch * 2));
				if (FAILED(hr = pWriter->SetInputMediaType(as, pIn, nullptr)))
				{
					e = HrText("audio input PCM -> AAC (SetInputMediaType)", hr);
					break;
				}
				SafeRelease(pIn);
			}
			if (FAILED(hr = pWriter->BeginWriting()))
			{
				e = HrText("BeginWriting", hr);
				break;
			}
		}
		while (false);
		SafeRelease(pIn);
		SafeRelease(pOut);
		SafeRelease(pAttr);
		if (!e.empty())
		{
			SafeRelease(pWriter);
			DeleteFileW(tempPath.c_str());
			std::lock_guard<std::mutex> l(mutex);
			error = e + (hardware ? " (hardware encoders allowed)" : "");
			return false;
		}
		return true;
	}

	void Run()
	{
		SMfScope       mf;
		IMFSinkWriter* pWriter = nullptr;
		DWORD          vs = 0, as = 0;
		bool           ok = SUCCEEDED(mf.hrMf) && (Setup(pWriter, vs, as, true) || Setup(pWriter, vs, as, false));
		{
			std::lock_guard<std::mutex> l(mutex);
			if (FAILED(mf.hrMf))
				error = HrText("Media Foundation start (MFStartup)", mf.hrMf);
			else if (ok)
				error.clear();   // the hardware attempt's message, if any
			started = true;
			setupOk = ok;
			if (!ok)
				failed = true;
			cv.notify_all();
		}
		while (ok)
		{
			SItem item;
			{
				std::unique_lock<std::mutex> l(mutex);
				cv.wait(l, [&] { return !queue.empty() || abort; });
				if (abort)
					break;
				item = std::move(queue.front());
				queue.pop_front();
				if (item.video && !item.end)
					--videoQueued;
				cv.notify_all();
			}
			if (item.end)
			{
				const HRESULT hr = pWriter->Finalize();
				if (FAILED(hr))
					SetError(HrText("Finalize", hr));
				else
				{
					std::lock_guard<std::mutex> l(mutex);
					finalized = true;
				}
				break;
			}
			IMFMediaBuffer* pBuf = nullptr;
			IMFSample*      pSample = nullptr;
			HRESULT         hr = MFCreateMemoryBuffer(DWORD(item.bytes.size()), &pBuf);
			BYTE*           pData = nullptr;
			if (SUCCEEDED(hr) && SUCCEEDED(hr = pBuf->Lock(&pData, nullptr, nullptr)))
			{
				memcpy(pData, item.bytes.data(), item.bytes.size());
				pBuf->Unlock();
				pBuf->SetCurrentLength(DWORD(item.bytes.size()));
				if (SUCCEEDED(hr = MFCreateSample(&pSample)))
				{
					pSample->AddBuffer(pBuf);
					pSample->SetSampleTime(item.time);
					pSample->SetSampleDuration(item.duration);
					hr = pWriter->WriteSample(item.video ? vs : as, pSample);
				}
			}
			SafeRelease(pSample);
			SafeRelease(pBuf);
			if (FAILED(hr))
			{
				SetError(HrText(item.video ? "WriteSample (video)" : "WriteSample (audio)", hr));
				break;
			}
			if (item.video)
				++framesWritten;
		}
		SafeRelease(pWriter);   // without Finalize the file is incomplete: deleted by the owner
		std::lock_guard<std::mutex> l(mutex);
		done = true;
		cv.notify_all();
	}

	void Push(SItem&& item)
	{
		std::unique_lock<std::mutex> l(mutex);
		// at most a few frames wait for the encoder (each 1080p frame is 8 MB)
		cv.wait(l, [&] { return videoQueued < 4 || failed || done; });
		if (item.video && !item.end)
			++videoQueued;
		queue.push_back(std::move(item));
		cv.notify_all();
	}
};

std::unique_ptr<CMp4Writer> CMp4Writer::Create(const char* utf8Path, const SWriterSettings& s, std::string& error)
{
	if (s.width < 16 || s.height < 16 || (s.width & 1) || (s.height & 1) || s.fps < 1 || s.fps > 240)
	{
		error = "the size must be even and at least 16, the rate 1..240";
		return nullptr;
	}
	if (s.audioRate != 0 && s.audioRate != 44100 && s.audioRate != 48000)
	{
		error = "the AAC encoder takes 44100 or 48000 Hz";
		return nullptr;
	}
	std::unique_ptr<CMp4Writer> w(new CMp4Writer());
	w->m_p.reset(new SImpl());
	SImpl& p = *w->m_p;
	p.s = s;
	p.finalPath = Wide(utf8Path);
	std::wstring base = p.finalPath;
	const size_t dot = base.find_last_of(L'.');
	const size_t slash = base.find_last_of(L"\\/");
	if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash))
		base = base.substr(0, dot);
	p.tempPath = base + L".part.mp4";
	DeleteFileW(p.tempPath.c_str());
	p.worker = std::thread([&p] { p.Run(); });
	std::unique_lock<std::mutex> l(p.mutex);
	p.cv.wait(l, [&] { return p.started; });
	if (!p.setupOk)
	{
		error = p.error;
		l.unlock();
		w->Abort();
		return nullptr;
	}
	return w;
}

CMp4Writer::~CMp4Writer()
{
	if (m_p && !m_p->finalized)
		Abort();
	else if (m_p && m_p->worker.joinable())
		m_p->worker.join();
}

bool CMp4Writer::AddFrame(const uint8_t* rgba)
{
	SImpl& p = *m_p;
	if (p.failed)
		return false;
	SImpl::SItem it;
	const size_t n = size_t(p.s.width) * size_t(p.s.height) * 4;
	it.bytes.resize(n);
	// R G B A -> B G R X (RGB32)
	const uint8_t* s = rgba;
	uint8_t*       d = it.bytes.data();
	for (size_t i = 0; i < n; i += 4)
	{
		d[i] = s[i + 2];
		d[i + 1] = s[i + 1];
		d[i + 2] = s[i];
		d[i + 3] = 255;
	}
	const int64_t f = p.framesQueued++;
	it.time = FrameTime100ns(f, p.s.fps);
	it.duration = FrameTime100ns(f + 1, p.s.fps) - it.time;
	p.Push(std::move(it));
	return !p.failed;
}

bool CMp4Writer::AddAudio(const int16_t* samples, int64_t frames)
{
	SImpl& p = *m_p;
	if (p.failed || p.s.audioRate <= 0 || frames <= 0)
		return !p.failed;
	const int ch = p.s.audioChannels == 1 ? 1 : 2;
	SImpl::SItem it;
	it.video = false;
	it.bytes.resize(size_t(frames) * ch * 2);
	memcpy(it.bytes.data(), samples, it.bytes.size());
	it.time = p.audioFrames * 10000000ll / p.s.audioRate;
	p.audioFrames += frames;
	it.duration = p.audioFrames * 10000000ll / p.s.audioRate - it.time;
	p.Push(std::move(it));
	return !p.failed;
}

bool CMp4Writer::Finish(std::string& error)
{
	SImpl& p = *m_p;
	if (!p.failed)
	{
		SImpl::SItem end;
		end.end = true;
		p.Push(std::move(end));
	}
	if (p.worker.joinable())
		p.worker.join();
	if (!p.finalized)
	{
		error = p.error.empty() ? "the encoder stopped" : p.error;
		DeleteFileW(p.tempPath.c_str());
		return false;
	}
	if (!MoveFileExW(p.tempPath.c_str(), p.finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED))
	{
		error = HrText("rename of the finished file (it may be open in a player)", HRESULT_FROM_WIN32(GetLastError()));
		DeleteFileW(p.tempPath.c_str());
		p.finalized = false;
		return false;
	}
	return true;
}

void CMp4Writer::Abort()
{
	if (!m_p)
		return;
	SImpl& p = *m_p;
	{
		std::lock_guard<std::mutex> l(p.mutex);
		p.abort = true;
		p.cv.notify_all();
	}
	if (p.worker.joinable())
		p.worker.join();
	p.finalized = false;
	DeleteFileW(p.tempPath.c_str());
}

int64_t CMp4Writer::FramesQueued() const  { return m_p->framesQueued; }
int64_t CMp4Writer::FramesWritten() const { return m_p->framesWritten; }

std::string CMp4Writer::Error() const
{
	std::lock_guard<std::mutex> l(m_p->mutex);
	return m_p->error;
}

// ---------------------------------------------------------------------------------------------
// PNG, probe, extraction

bool WritePng(const char* utf8Path, const uint8_t* rgba, int width, int height, std::string& error)
{
	return WritePngRaw(Wide(utf8Path).c_str(), rgba, width, height, width * 4, false, error);
}

bool ProbeMedia(const char* utf8Path, bool countFrames, SMediaInfo& out, std::string& error)
{
	out = SMediaInfo();
	SMfScope         mf;
	IMFSourceReader* pReader = nullptr;
	HRESULT          hr = MFCreateSourceReaderFromURL(Wide(utf8Path).c_str(), nullptr, &pReader);
	if (FAILED(hr))
	{
		error = HrText("open (MFCreateSourceReaderFromURL)", hr);
		return false;
	}
	PROPVARIANT var;
	PropVariantInit(&var);
	if (SUCCEEDED(pReader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &var)) && var.vt == VT_UI8)
		out.durationS = double(var.uhVal.QuadPart) / 1e7;
	PropVariantClear(&var);
	IMFMediaType* pType = nullptr;
	if (SUCCEEDED(pReader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &pType)))
	{
		out.hasVideo = true;
		GUID sub = GUID_NULL;
		pType->GetGUID(MF_MT_SUBTYPE, &sub);
		out.videoSubtype = GuidName(sub);
		UINT32 w = 0, h = 0, num = 0, den = 0;
		MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h);
		MFGetAttributeRatio(pType, MF_MT_FRAME_RATE, &num, &den);
		out.width = int(w);
		out.height = int(h);
		out.fps = den ? double(num) / den : 0.0;
		SafeRelease(pType);
	}
	if (SUCCEEDED(pReader->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &pType)))
	{
		out.hasAudio = true;
		GUID sub = GUID_NULL;
		pType->GetGUID(MF_MT_SUBTYPE, &sub);
		out.audioSubtype = GuidName(sub);
		out.audioRate = int(MFGetAttributeUINT32(pType, MF_MT_AUDIO_SAMPLES_PER_SECOND, 0));
		out.audioChannels = int(MFGetAttributeUINT32(pType, MF_MT_AUDIO_NUM_CHANNELS, 0));
		SafeRelease(pType);
	}
	if (out.hasAudio)
	{
		// the first audio sample's time stamp (compressed, no decode)
		pReader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
		pReader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
		DWORD      flags = 0;
		LONGLONG   ts = 0;
		IMFSample* pSample = nullptr;
		if (SUCCEEDED(pReader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, &ts, &pSample)) && pSample)
			out.firstAudioS = double(ts) / 1e7;
		SafeRelease(pSample);
		PROPVARIANT pos;
		InitPropVariantFromInt64(0, &pos);
		pReader->SetCurrentPosition(GUID_NULL, pos);
		PropVariantClear(&pos);
	}
	if (countFrames && out.hasVideo)
	{
		// a reader of its own: after the audio probe's seek the first video samples were skipped (counted 5615 of 5633, first at 0.3 s)
		SafeRelease(pReader);
		if (FAILED(hr = MFCreateSourceReaderFromURL(Wide(utf8Path).c_str(), nullptr, &pReader)))
		{
			error = HrText("open (MFCreateSourceReaderFromURL)", hr);
			return false;
		}
		pReader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
		pReader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
		for (;;)
		{
			DWORD      flags = 0;
			LONGLONG   ts = 0;
			IMFSample* pSample = nullptr;
			hr = pReader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &pSample);
			if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
			{
				SafeRelease(pSample);
				break;
			}
			if (pSample)
			{
				if (out.videoFrames == 0)
					out.firstVideoS = double(ts) / 1e7;
				out.lastVideoS = double(ts) / 1e7;
				++out.videoFrames;
			}
			SafeRelease(pSample);
		}
	}
	SafeRelease(pReader);
	return true;
}

int ExtractFrames(const char* utf8Path, const std::vector<int64_t>& indices, const char* outPrefix, std::string& error)
{
	SMfScope         mf;
	IMFAttributes*   pAttr = nullptr;
	IMFSourceReader* pReader = nullptr;
	IMFMediaType*    pWant = nullptr;
	IMFMediaType*    pGot = nullptr;
	int              written = 0;
	MFCreateAttributes(&pAttr, 1);
	pAttr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
	HRESULT hr = MFCreateSourceReaderFromURL(Wide(utf8Path).c_str(), pAttr, &pReader);
	SafeRelease(pAttr);
	if (FAILED(hr))
	{
		error = HrText("open (MFCreateSourceReaderFromURL)", hr);
		return 0;
	}
	pReader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
	pReader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
	UINT32 dispW = 0, dispH = 0, rateNum = 0, rateDen = 0;
	{
		IMFMediaType* pNative = nullptr;
		if (SUCCEEDED(pReader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &pNative)))
		{
			MFGetAttributeSize(pNative, MF_MT_FRAME_SIZE, &dispW, &dispH);
			MFGetAttributeRatio(pNative, MF_MT_FRAME_RATE, &rateNum, &rateDen);
		}
		SafeRelease(pNative);
	}
	const double fps = rateNum && rateDen ? double(rateNum) / rateDen : 0.0;
	MFCreateMediaType(&pWant);
	pWant->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
	pWant->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
	hr = pReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, pWant);
	SafeRelease(pWant);
	if (FAILED(hr) || FAILED(hr = pReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &pGot)))
	{
		error = HrText("RGB32 output (SetCurrentMediaType)", hr);
		SafeRelease(pReader);
		return 0;
	}
	UINT32 w = 0, h = 0;
	MFGetAttributeSize(pGot, MF_MT_FRAME_SIZE, &w, &h);
	const INT32 defStride = INT32(MFGetAttributeUINT32(pGot, MF_MT_DEFAULT_STRIDE, UINT32(w * 4)));
	SafeRelease(pGot);
	if (!dispW || !dispH)
	{
		dispW = w;
		dispH = h;
	}
	// the frame index of a sample is its time stamp x the frame rate (the writer stamps frame n at n / fps); far ahead the reader seeks
	// (to the key frame before) instead of decoding every frame in between
	size_t  next = 0;
	int64_t index = -1;
	while (next < indices.size())
	{
		if (fps > 0 && double(indices[next]) / fps - double(std::max<int64_t>(index, 0)) / fps > 4.0)
		{
			PROPVARIANT pos;
			InitPropVariantFromInt64(LONGLONG((double(indices[next]) / fps - 2.0) * 1e7), &pos);
			pReader->SetCurrentPosition(GUID_NULL, pos);
			PropVariantClear(&pos);
		}
		DWORD      flags = 0;
		LONGLONG   ts = 0;
		IMFSample* pSample = nullptr;
		hr = pReader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &pSample);
		if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
		{
			SafeRelease(pSample);
			break;
		}
		if (!pSample)
			continue;
		index = fps > 0 ? int64_t(std::llround(double(ts) / 1e7 * fps)) : index + 1;
		if (index == indices[next])
		{
			IMFMediaBuffer* pBuf = nullptr;
			if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuf)))
			{
				BYTE* pData = nullptr;
				DWORD len = 0;
				if (SUCCEEDED(pBuf->Lock(&pData, nullptr, &len)))
				{
					// a negative stride: bottom row first
					const int     stride = defStride;
					const uint8_t* first = stride < 0 ? pData + size_t(-stride) * (h - 1) : pData;
					char          name[1024];
					std::snprintf(name, sizeof(name), "%s_%06lld.png", outPrefix, static_cast<long long>(index));
					std::string e;
					if (WritePngRaw(Wide(name).c_str(), first, int(std::min(w, dispW)), int(std::min(h, dispH)), stride, true, e))
						++written;
					else if (error.empty())
						error = e;
					pBuf->Unlock();
				}
				SafeRelease(pBuf);
			}
		}
		while (next < indices.size() && indices[next] <= index)
			++next;
		SafeRelease(pSample);
	}
	SafeRelease(pReader);
	return written;
}

bool DecodeAudioStream(const char* utf8Path, int& rate, int& channels, std::vector<int16_t>& samples, std::string& error)
{
	samples.clear();
	SMfScope         mf;
	IMFSourceReader* pReader = nullptr;
	IMFMediaType*    pWant = nullptr;
	IMFMediaType*    pGot = nullptr;
	HRESULT          hr = MFCreateSourceReaderFromURL(Wide(utf8Path).c_str(), nullptr, &pReader);
	if (FAILED(hr))
	{
		error = HrText("open (MFCreateSourceReaderFromURL)", hr);
		return false;
	}
	pReader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
	pReader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
	MFCreateMediaType(&pWant);
	pWant->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
	pWant->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
	pWant->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
	hr = pReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, pWant);
	SafeRelease(pWant);
	if (FAILED(hr) || FAILED(hr = pReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &pGot)))
	{
		error = HrText("PCM output (SetCurrentMediaType)", hr);
		SafeRelease(pReader);
		return false;
	}
	rate = int(MFGetAttributeUINT32(pGot, MF_MT_AUDIO_SAMPLES_PER_SECOND, 0));
	channels = int(MFGetAttributeUINT32(pGot, MF_MT_AUDIO_NUM_CHANNELS, 0));
	SafeRelease(pGot);
	for (;;)
	{
		DWORD      flags = 0;
		IMFSample* pSample = nullptr;
		hr = pReader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &pSample);
		if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
		{
			SafeRelease(pSample);
			break;
		}
		IMFMediaBuffer* pBuf = nullptr;
		if (pSample && SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuf)))
		{
			BYTE* pData = nullptr;
			DWORD len = 0;
			if (SUCCEEDED(pBuf->Lock(&pData, nullptr, &len)))
			{
				const size_t n = len / 2;
				const size_t at = samples.size();
				samples.resize(at + n);
				memcpy(samples.data() + at, pData, n * 2);
				pBuf->Unlock();
			}
			SafeRelease(pBuf);
		}
		SafeRelease(pSample);
	}
	SafeRelease(pReader);
	return rate > 0 && channels > 0;
}

} // namespace VideoWin
} // namespace CryMMD
