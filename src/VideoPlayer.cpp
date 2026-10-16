/*
 * VideoPlayer.cpp
 *
 * FFmpeg + WASAPI implementation of the looping backdrop player.
 *
 * Threading model: one worker thread owns FFmpeg decode, the audio output
 * (WASAPI shared mode) and the presentation clock. The launcher's render
 * thread only calls PollFrame()/GetClock(), which read lock-protected state.
 *
 * Sync model: whenever audio is being fed to WASAPI the device position is
 * the master clock (video chases it); without audio, a monotonic clock
 * anchored to the first video frame drives presentation. Frames that would
 * fall behind are dropped at the App boundary - fine for a background that
 * must never make the UI stutter.
 *
 * The FFmpeg DLLs are late-bound through LoadLibraryW/GetProcAddress so the
 * executable itself has no import-time dependency on them: a missing or
 * incompatible install simply reports a failure and the launcher keeps
 * running with the photo background.
 */
#include "VideoPlayer.h"

// windows.h defines min/max macros that would corrupt std::min/std::max calls.
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cmath>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <ksmedia.h>

#include <wrl/client.h>

#include "Platform.h"

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

namespace {

// CLSID_MMDeviceEnumerator (BCDE0395-E52F-467C-8E3D-C4579291692E), declared in
// the SDK headers but only defined in uuid.lib. Defined here so the launcher
// links without that dependency regardless of the installed Windows SDK.
const CLSID kCLSID_MMDeviceEnumerator = { 0xBCDE0395, 0xE52F, 0x467C,
	{ 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };

} // namespace

#ifdef SEL_HAS_FFMPEG
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/buffer.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libavutil/rational.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}
#endif

namespace se {

namespace {

constexpr int kFrameW = kVideoFrameWidth;
constexpr int kFrameH = kVideoFrameHeight;
constexpr int kFrameBytes = kFrameW * kFrameH * 4;

// Opening the container and reading the stream info can block for a while on
// slow disks, network shares or damaged files. The launcher only calls
// PollFrame() once the state reads Playing, so if that transition is published
// too early the renderer asks for frames that do not exist yet and the video
// stays black for seconds after the window appears. Bound the wait so a
// pathological file degrades to a reported failure instead of a hung thread.
// App.cpp's kFirstFrameTimeoutSeconds is the outer cap over this one.
constexpr DWORD kOpenTimeoutMs = 15000;

constexpr UINT32 kSampleRate = 48000; // output rate; matches the device mix format
constexpr int kChannels = 2;

// Maximum frame lead accepted by the renderer.
constexpr double kPaceAhead = 0.008;
// Bound queued frames and decoder lead to avoid bursts.
constexpr size_t kVideoQueueDepth = 3;
constexpr double kDecodeAhead = 0.080;

void SleepMs(DWORD ms)
{
	Sleep(ms);
}

#ifdef SEL_HAS_FFMPEG

// ---------------------------------------------------------------------------
// Late-bound FFmpeg entry points (avutil, swresample, swscale, avcodec, avformat)
// ---------------------------------------------------------------------------

struct FnTable {
	// libavutil
	void (*av_log_set_callback)(void (*)(void*, int, const char*, va_list)) = nullptr;
	unsigned (*av_pix_fmt_get_chroma_sub_sample)(enum AVPixelFormat, int*, int*) = nullptr;
	const AVPixFmtDescriptor* (*av_pix_fmt_desc_get)(enum AVPixelFormat) = nullptr;
	void (*av_channel_layout_default)(AVChannelLayout*, int) = nullptr;
	void (*av_channel_layout_uninit)(AVChannelLayout*) = nullptr;

	// libswresample
	SwrContext* (*swr_alloc)(void) = nullptr;
	int (*swr_alloc_set_opts2)(SwrContext**, const AVChannelLayout*, enum AVSampleFormat, int,
		const AVChannelLayout*, enum AVSampleFormat, int, int, void*) = nullptr;
	int (*swr_init)(SwrContext*) = nullptr;
	int (*swr_convert)(SwrContext*, uint8_t**, int, const uint8_t**, int) = nullptr;
	int64_t (*swr_get_delay)(SwrContext*, int64_t) = nullptr;
	void (*swr_free)(SwrContext**) = nullptr;

	// libswscale
	SwsContext* (*sws_getContext)(int, int, enum AVPixelFormat, int, int, enum AVPixelFormat, int,
		SwsFilter*, const double*, const double*) = nullptr;
	int (*sws_scale)(SwsContext*, const uint8_t* const[], const int[], int, int, uint8_t* const[], const int[]) = nullptr;
	void (*sws_freeContext)(SwsContext*) = nullptr;

	// libavcodec
	const AVCodec* (*avcodec_find_decoder)(enum AVCodecID) = nullptr;
	AVCodecContext* (*avcodec_alloc_context3)(const AVCodec*) = nullptr;
	int (*avcodec_parameters_to_context)(AVCodecContext*, const AVCodecParameters*) = nullptr;
	int (*avcodec_open2)(AVCodecContext*, const AVCodec*, AVDictionary**) = nullptr;
	int (*avcodec_send_packet)(AVCodecContext*, const AVPacket*) = nullptr;
	int (*avcodec_receive_frame)(AVCodecContext*, AVFrame*) = nullptr;
	void (*avcodec_flush_buffers)(AVCodecContext*) = nullptr;
	void (*avcodec_free_context)(AVCodecContext**) = nullptr;
	const AVCodecHWConfig* (*avcodec_get_hw_config)(const AVCodec*, int) = nullptr;
	AVPacket* (*av_packet_alloc)(void) = nullptr;
	void (*av_packet_unref)(AVPacket*) = nullptr;
	void (*av_packet_free)(AVPacket**) = nullptr;
	AVFrame* (*av_frame_alloc)(void) = nullptr;
	void (*av_frame_unref)(AVFrame*) = nullptr;
	void (*av_frame_free)(AVFrame**) = nullptr;
	AVBufferRef* (*av_buffer_ref)(const AVBufferRef*) = nullptr;
	void (*av_buffer_unref)(AVBufferRef**) = nullptr;
	int (*av_hwdevice_ctx_create)(AVBufferRef**, enum AVHWDeviceType, const char*, AVDictionary*, int) = nullptr;
	int (*av_hwframe_transfer_data)(AVFrame*, const AVFrame*, int) = nullptr;

	// libavformat
	AVFormatContext* (*avformat_alloc_context)(void) = nullptr;
	int (*avformat_open_input)(AVFormatContext**, const char*, const AVInputFormat*, AVDictionary**) = nullptr;
	int (*avformat_find_stream_info)(AVFormatContext*, AVDictionary**) = nullptr;
	void (*avformat_close_input)(AVFormatContext**) = nullptr;
	int (*av_read_frame)(AVFormatContext*, AVPacket*) = nullptr;
	int (*av_seek_frame)(AVFormatContext*, int, int64_t, int) = nullptr;
	int (*av_find_best_stream)(AVFormatContext*, enum AVMediaType, int, int, const AVCodec**, int) = nullptr;
};

static FnTable g_fns;
#define F(member) (g_fns.member)

bool g_fns_loaded = false;
bool g_fns_ok = false;
HMODULE g_ffmpeg_modules[5] = {};

void QuietLog(void*, int, const char*, va_list) {}

bool LoadFns()
{
	if (g_fns_loaded)
		return g_fns_ok;
	g_fns_loaded = true;

	const std::string dll_dir = JoinPath(ExeDirectory(), "SELauncher");
	// Let the versioned DLLs resolve each other from the same folder.
	SetDllDirectoryW(ToWide(dll_dir).c_str());

	const char* names[] = {
		"avutil-61.dll", "swresample-7.dll", "swscale-10.dll", "avcodec-63.dll", "avformat-63.dll",
	};
	for (int i = 0; i < 5; ++i)
	{
		g_ffmpeg_modules[i] = LoadLibraryW(ToWide(JoinPath(dll_dir, names[i])).c_str());
		if (!g_ffmpeg_modules[i])
			return false;
	}

	FnTable ft;
	bool ok = true;
#define LOAD(mod, name, out) \
	out = reinterpret_cast<decltype(out)>(GetProcAddress(g_ffmpeg_modules[mod], name)); \
	ok = ok && (out != nullptr);

	LOAD(0, "av_log_set_callback", ft.av_log_set_callback);
	LOAD(0, "av_pix_fmt_get_chroma_sub_sample", ft.av_pix_fmt_get_chroma_sub_sample);
	LOAD(0, "av_pix_fmt_desc_get", ft.av_pix_fmt_desc_get);
	LOAD(0, "av_channel_layout_default", ft.av_channel_layout_default);
	LOAD(0, "av_channel_layout_uninit", ft.av_channel_layout_uninit);

	LOAD(1, "swr_alloc", ft.swr_alloc);
	LOAD(1, "swr_alloc_set_opts2", ft.swr_alloc_set_opts2);
	LOAD(1, "swr_init", ft.swr_init);
	LOAD(1, "swr_convert", ft.swr_convert);
	LOAD(1, "swr_get_delay", ft.swr_get_delay);
	LOAD(1, "swr_free", ft.swr_free);

	LOAD(2, "sws_getContext", ft.sws_getContext);
	LOAD(2, "sws_scale", ft.sws_scale);
	LOAD(2, "sws_freeContext", ft.sws_freeContext);

	LOAD(3, "avcodec_find_decoder", ft.avcodec_find_decoder);
	LOAD(3, "avcodec_alloc_context3", ft.avcodec_alloc_context3);
	LOAD(3, "avcodec_parameters_to_context", ft.avcodec_parameters_to_context);
	LOAD(3, "avcodec_open2", ft.avcodec_open2);
	LOAD(3, "avcodec_send_packet", ft.avcodec_send_packet);
	LOAD(3, "avcodec_receive_frame", ft.avcodec_receive_frame);
	LOAD(3, "avcodec_flush_buffers", ft.avcodec_flush_buffers);
	LOAD(3, "avcodec_free_context", ft.avcodec_free_context);
	ft.avcodec_get_hw_config = reinterpret_cast<decltype(ft.avcodec_get_hw_config)>(GetProcAddress(g_ffmpeg_modules[3], "avcodec_get_hw_config"));
	LOAD(3, "av_packet_alloc", ft.av_packet_alloc);
	LOAD(3, "av_packet_unref", ft.av_packet_unref);
	LOAD(3, "av_packet_free", ft.av_packet_free);
	// av_frame_* live in libavutil, not libavcodec.
	LOAD(0, "av_frame_alloc", ft.av_frame_alloc);
	LOAD(0, "av_frame_unref", ft.av_frame_unref);
	LOAD(0, "av_frame_free", ft.av_frame_free);
	ft.av_buffer_ref = reinterpret_cast<decltype(ft.av_buffer_ref)>(GetProcAddress(g_ffmpeg_modules[0], "av_buffer_ref"));
	ft.av_buffer_unref = reinterpret_cast<decltype(ft.av_buffer_unref)>(GetProcAddress(g_ffmpeg_modules[0], "av_buffer_unref"));
	ft.av_hwdevice_ctx_create = reinterpret_cast<decltype(ft.av_hwdevice_ctx_create)>(GetProcAddress(g_ffmpeg_modules[0], "av_hwdevice_ctx_create"));
	ft.av_hwframe_transfer_data = reinterpret_cast<decltype(ft.av_hwframe_transfer_data)>(GetProcAddress(g_ffmpeg_modules[0], "av_hwframe_transfer_data"));

	LOAD(4, "avformat_alloc_context", ft.avformat_alloc_context);
	LOAD(4, "avformat_open_input", ft.avformat_open_input);
	LOAD(4, "avformat_find_stream_info", ft.avformat_find_stream_info);
	LOAD(4, "avformat_close_input", ft.avformat_close_input);
	LOAD(4, "av_read_frame", ft.av_read_frame);
	LOAD(4, "av_seek_frame", ft.av_seek_frame);
	LOAD(4, "av_find_best_stream", ft.av_find_best_stream);

#undef LOAD

	if (!ok)
	{
		for (HMODULE& module : g_ffmpeg_modules)
		{
			if (module)
				FreeLibrary(module);
			module = nullptr;
		}
		return false;
	}

	g_fns = ft;
	g_fns_ok = true;
	// FFmpeg would otherwise spam the debug output with its own logging.
	g_fns.av_log_set_callback(QuietLog);
	return true;
}

struct AudioChunk {
	double pts = 0.0; // stream pts (seconds) of the first sample
	std::vector<float> samples; // interleaved stereo float
};

#endif // SEL_HAS_FFMPEG

} // namespace

// ---------------------------------------------------------------------------
// VideoPlayer implementation
// ---------------------------------------------------------------------------

struct VideoPlayer::Impl {
	// -- common state (always compiled) -------------------------------------
	std::atomic<bool> stop{ true };
	HANDLE thread = nullptr;
	std::string path;
	bool sound_on = true;

	CRITICAL_SECTION state_lock;
	State state = State::Idle;
	std::string error;

	// Published frame (frame_lock_): worker writes, render thread reads.
	CRITICAL_SECTION frame_lock;
	struct VideoFrame {
		double pts = 0.0;
		std::vector<unsigned char> bgra;
	};
	std::deque<VideoFrame> ready_frames;
	std::deque<std::vector<unsigned char>> free_frame_buffers;
	bool video_anchor_set = false;

	// Clock + audio state (audio_lock_).
	CRITICAL_SECTION audio_lock;
	LARGE_INTEGER qpc_freq{};
	LARGE_INTEGER qpc_time_anchor{};
	double qpc_clock_anchor = 0.0;

	Impl()
	{
		InitializeCriticalSection(&state_lock);
		InitializeCriticalSection(&frame_lock);
		InitializeCriticalSection(&audio_lock);
		QueryPerformanceFrequency(&qpc_freq);
		QueryPerformanceCounter(&qpc_time_anchor);
#ifdef SEL_HAS_FFMPEG
		line_bgra.assign(kFrameBytes, 0);
		for (size_t i = 0; i < kVideoQueueDepth; ++i)
		{
			std::vector<unsigned char> buffer(kFrameBytes, 0);
			free_frame_buffers.push_back(std::move(buffer));
		}
#endif
	}

	~Impl()
	{
		DeleteCriticalSection(&state_lock);
		DeleteCriticalSection(&frame_lock);
		DeleteCriticalSection(&audio_lock);
	}

	void SetState(State next, const std::string& message)
	{
		EnterCriticalSection(&state_lock);
		state = next;
		error = message;
		LeaveCriticalSection(&state_lock);
	}

#ifdef SEL_HAS_FFMPEG

	// -- decoding ------------------------------------------------------------
	AVFormatContext* fmt = nullptr;
	int vstream = -1;
	int astream = -1;
	AVCodecContext* vcodec = nullptr;
	AVCodecContext* acodec = nullptr;
	SwsContext* sws = nullptr;
	SwrContext* swr = nullptr;
	AVPacket* packet = nullptr;
	AVFrame* frame = nullptr;
	AVFrame* transfer_frame = nullptr;
	enum AVPixelFormat hw_pix_fmt = AV_PIX_FMT_NONE;
	enum AVPixelFormat sws_src_fmt = AV_PIX_FMT_NONE;
	int sws_src_w = 0;
	int sws_src_h = 0;
	bool using_hw_decode = false;

	std::vector<unsigned char> line_bgra; // scratch output frame
	std::vector<unsigned char> audio_scratch;

	int src_w = 0;
	int src_h = 0;
	int crop_x = 0;
	int crop_y = 0;
	int crop_w = 0;
	int crop_h = 0;

	// -- clock + audio -------------------------------------------------------
	bool has_audio = false;
	bool audio_started = false;
	bool audio_pts_base_set = false;
	double audio_pts_base = 0.0;
	unsigned long long written_frames = 0;
	UINT32 padded_frames = 0;
	std::deque<AudioChunk> fifo;

	Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
	Microsoft::WRL::ComPtr<IMMDevice> audio_device;
	Microsoft::WRL::ComPtr<IAudioClient> audio_client;
	Microsoft::WRL::ComPtr<IAudioRenderClient> render_client;
	Microsoft::WRL::ComPtr<ISimpleAudioVolume> audio_volume;
	UINT32 buffer_frames = 0;

	double NowQpcSeconds() const
	{
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		return static_cast<double>(now.QuadPart - qpc_time_anchor.QuadPart) /
			static_cast<double>(qpc_freq.QuadPart);
	}

	// Call with audio_lock held. During playback, use submitted-minus-padded
	// frames as the audio clock so video pauses with audio during a brief decode
	// spike instead of running ahead. Before WASAPI starts (or if audio fails),
	// use the monotonic clock.
	double ClockLocked() const
	{
		if (audio_started && audio_pts_base_set && audio_client)
		{
			const UINT64 consumed = written_frames > padded_frames ? written_frames - padded_frames : 0;
			return audio_pts_base + static_cast<double>(consumed) / kSampleRate;
		}
		return qpc_clock_anchor + NowQpcSeconds();
	}

	static enum AVPixelFormat SelectHardwareFormat(AVCodecContext* context, const enum AVPixelFormat* formats)
	{
		const auto* self = static_cast<const Impl*>(context->opaque);
		if (!self || !formats)
			return AV_PIX_FMT_NONE;
		for (const enum AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format)
		{
			if (*format == self->hw_pix_fmt)
				return *format;
		}
		return AV_PIX_FMT_NONE;
	}

	void ConfigureSoftwareThreads(AVCodecContext* context)
	{
		SYSTEM_INFO cpu_info = {};
		GetSystemInfo(&cpu_info);
		const int cores = static_cast<int>(cpu_info.dwNumberOfProcessors ? cpu_info.dwNumberOfProcessors : 1u);
		// Limit CPU use while allowing multicore software decode.
		context->thread_count = (std::min)(cores, 4);
		context->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
	}

	bool TryOpenHardwareDecoder(const AVCodec* decoder, const AVCodecParameters* parameters)
	{
		if (!F(avcodec_get_hw_config) || !F(av_hwdevice_ctx_create) || !F(av_buffer_ref) ||
			!F(av_buffer_unref) || !F(av_hwframe_transfer_data))
			return false;

		for (int i = 0; ; ++i)
		{
			const AVCodecHWConfig* config = F(avcodec_get_hw_config)(decoder, i);
			if (!config)
				break;
			// Try D3D11VA before DXVA2 for older Intel GPUs.
			if ((config->device_type != AV_HWDEVICE_TYPE_D3D11VA &&
				config->device_type != AV_HWDEVICE_TYPE_DXVA2) ||
				(config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) == 0)
				continue;

			AVBufferRef* device = nullptr;
			if (F(av_hwdevice_ctx_create)(&device, config->device_type, nullptr, nullptr, 0) < 0 || !device)
				continue;

			AVCodecContext* candidate = F(avcodec_alloc_context3)(decoder);
			if (candidate && F(avcodec_parameters_to_context)(candidate, parameters) >= 0)
			{
				hw_pix_fmt = config->pix_fmt;
				candidate->opaque = this;
				candidate->get_format = &Impl::SelectHardwareFormat;
				candidate->hw_device_ctx = F(av_buffer_ref)(device);
				if (candidate->hw_device_ctx && F(avcodec_open2)(candidate, decoder, nullptr) >= 0)
				{
					transfer_frame = F(av_frame_alloc)();
					if (transfer_frame)
					{
						vcodec = candidate;
						using_hw_decode = true;
						F(av_buffer_unref)(&device);
						return true;
					}
				}
				F(avcodec_free_context)(&candidate);
			}
			else if (candidate)
			{
				F(avcodec_free_context)(&candidate);
			}
			hw_pix_fmt = AV_PIX_FMT_NONE;
			F(av_buffer_unref)(&device);
		}
		return false;
	}

	// ----------------------------------------------------------------- FFmpeg
	bool OpenFile(const std::string& path_utf8, std::string& out_error)
	{
		fmt = F(avformat_alloc_context)();
		if (!fmt)
		{
			out_error = "avformat_alloc_context failed";
			return false;
		}
		// Bound the time FFmpeg may spend probing the container: a slow or
		// damaged file must not leave the worker stuck before the first frame.
		// (The field is set by value, so it is a private copy of the context.)
		fmt->interrupt_callback.callback = &Impl::InterruptCb;
		fmt->interrupt_callback.opaque = this;

		if (F(avformat_open_input)(&fmt, path_utf8.c_str(), nullptr, nullptr) < 0)
		{
			out_error = "cannot open video file";
			return false;
		}
		if (F(avformat_find_stream_info)(fmt, nullptr) < 0)
		{
			out_error = "cannot read video stream info";
			return false;
		}

		const AVCodec* decoder = nullptr;
		vstream = F(av_find_best_stream)(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
		if (vstream < 0 || !decoder)
		{
			out_error = "no video stream found";
			return false;
		}

		const AVCodecParameters* video_parameters = fmt->streams[vstream]->codecpar;
		if (!TryOpenHardwareDecoder(decoder, video_parameters))
		{
			vcodec = F(avcodec_alloc_context3)(decoder);
			if (!vcodec)
			{
				out_error = "video decoder allocation failed";
				return false;
			}
			if (F(avcodec_parameters_to_context)(vcodec, video_parameters) < 0)
			{
				out_error = "video parameters failed";
				return false;
			}
			ConfigureSoftwareThreads(vcodec);
			if (F(avcodec_open2)(vcodec, decoder, nullptr) < 0)
			{
				out_error = "video decoder failed to open";
				return false;
			}
		}

		src_w = vcodec->width;
		src_h = vcodec->height;
		if (src_w <= 0 || src_h <= 0)
		{
			out_error = "invalid video dimensions";
			return false;
		}

		// Cover-crop source rectangle -> exact 890x500 destination.
		const double scale = std::max(static_cast<double>(kFrameW) / src_w, static_cast<double>(kFrameH) / src_h);
		crop_w = static_cast<int>(kFrameW / scale);
		crop_h = static_cast<int>(kFrameH / scale);
		if (crop_w > src_w) crop_w = src_w;
		if (crop_h > src_h) crop_h = src_h;
		crop_w &= ~1; // keep the rect even for chroma alignment
		crop_h &= ~1;
		crop_x = ((src_w - crop_w) / 2) & ~1;
		crop_y = ((src_h - crop_h) / 2) & ~1;

		packet = F(av_packet_alloc)();
		frame = F(av_frame_alloc)();
		if (!packet || !frame)
		{
			out_error = "packet/frame allocation failed";
			return false;
		}

		// -- audio ---------------------------------------------------------
		// Open the audio stream whenever one exists; the sound toggle is
		// applied as a mute on the live session so toggling mid-play works.
		astream = F(av_find_best_stream)(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
		if (astream >= 0)
		{
			const AVCodec* adec = F(avcodec_find_decoder)(fmt->streams[astream]->codecpar->codec_id);
			if (adec)
			{
				acodec = F(avcodec_alloc_context3)(adec);
				if (acodec && F(avcodec_parameters_to_context)(acodec, fmt->streams[astream]->codecpar) == 0 &&
					F(avcodec_open2)(acodec, adec, nullptr) == 0)
				{
					AVChannelLayout out_layout = {};
					F(av_channel_layout_default)(&out_layout, kChannels);
					AVChannelLayout in_layout = {};
					F(av_channel_layout_default)(&in_layout, acodec->ch_layout.nb_channels > 0 ? acodec->ch_layout.nb_channels : 2);
					swr = F(swr_alloc)();
					if (swr && F(swr_alloc_set_opts2)(&swr, &out_layout, AV_SAMPLE_FMT_FLT, kSampleRate,
							&in_layout, acodec->sample_fmt, acodec->sample_rate, 0, nullptr) == 0 &&
						F(swr_init)(swr) == 0)
					{
						has_audio = true;
					}
					else if (swr)
					{
						F(swr_free)(&swr);
					}
					F(av_channel_layout_uninit)(&out_layout);
					F(av_channel_layout_uninit)(&in_layout);
				}
			}
		}
		if (!has_audio && acodec)
		{
			F(avcodec_free_context)(&acodec);
			acodec = nullptr;
		}

		return true;
	}

	// ----------------------------------------------------------------- WASAPI
	bool InitAudio()
	{
		HRESULT hr = CoCreateInstance(kCLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
		if (FAILED(hr))
			return false;
		hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &audio_device);
		if (FAILED(hr))
			return false;
		hr = audio_device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
			reinterpret_cast<void**>(audio_client.GetAddressOf()));
		if (FAILED(hr) || !audio_client)
			return false;

		WAVEFORMATEXTENSIBLE wave = {};
		wave.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
		wave.Format.nChannels = kChannels;
		wave.Format.nSamplesPerSec = kSampleRate;
		wave.Format.wBitsPerSample = 32;
		wave.Format.nBlockAlign = kChannels * 4;
		wave.Format.nAvgBytesPerSec = kSampleRate * kChannels * 4;
		wave.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
		wave.Samples.wValidBitsPerSample = 32;
		wave.dwChannelMask = 0x3; // FL | FR
		wave.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;

		// Ask WASAPI for a quarter-second of shared-mode buffering. Decoding runs
		// on one worker, so this absorbs short CPU spikes without audible gaps.
		constexpr REFERENCE_TIME kAudioBufferDuration = 2500000; // 250 ms, 100 ns units
		hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kAudioBufferDuration, 0,
			reinterpret_cast<WAVEFORMATEX*>(&wave), nullptr);
		if (FAILED(hr))
			hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 0, 0,
				reinterpret_cast<WAVEFORMATEX*>(&wave), nullptr);
		if (FAILED(hr))
		{
			hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
				AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
				kAudioBufferDuration, 0,
				reinterpret_cast<WAVEFORMATEX*>(&wave), nullptr);
			if (FAILED(hr))
				hr = audio_client->Initialize(AUDCLNT_SHAREMODE_SHARED,
					AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
					0, 0, reinterpret_cast<WAVEFORMATEX*>(&wave), nullptr);
			if (FAILED(hr))
				return false;
		}
		hr = audio_client->GetBufferSize(&buffer_frames);
		if (FAILED(hr) || buffer_frames == 0)
			return false;
		hr = audio_client->GetService(IID_PPV_ARGS(&render_client));
		if (FAILED(hr) || !render_client)
			return false;
		hr = audio_client->GetService(IID_PPV_ARGS(&audio_volume));
		if (SUCCEEDED(hr) && audio_volume)
		{
			audio_volume->SetMasterVolume(1.0f, nullptr);
			audio_volume->SetMute(!sound_on, nullptr);
		}
		return true;
	}

	void ReleaseAudio()
	{
		if (audio_client)
			audio_client->Stop();
		audio_client = nullptr;
		render_client = nullptr;
		audio_volume = nullptr;
		audio_device = nullptr;
		enumerator = nullptr;
		buffer_frames = 0;
	}

	void ResetClockAnchors()
	{
		QueryPerformanceCounter(&qpc_time_anchor);
		qpc_clock_anchor = 0.0;
		audio_started = false;
		audio_pts_base_set = false;
		audio_pts_base = 0.0;
		written_frames = 0;
		padded_frames = 0;
		fifo.clear();
		video_anchor_set = false;
	}

	void ClearVideoFrames()
	{
		EnterCriticalSection(&frame_lock);
		while (!ready_frames.empty())
		{
			free_frame_buffers.push_back(std::move(ready_frames.front().bgra));
			ready_frames.pop_front();
		}
		video_anchor_set = false;
		LeaveCriticalSection(&frame_lock);
	}

	// Audio is best-effort. If WASAPI refuses to start, or the endpoint
	// stalls, drop it and keep playing silently: the wall clock drives the
	// video, so no audio failure can stall the backdrop. Call with audio_lock.
	void DropAudioLocked()
	{
		ReleaseAudio();
		has_audio = false;
		audio_started = false;
		audio_pts_base_set = false;
		audio_pts_base = 0.0;
		written_frames = 0;
		padded_frames = 0;
		fifo.clear();
	}

	// Safety valve: drop audio that is already far behind the playback clock
	// (e.g. after a long stall) so a backlog can never build up and make the
	// sound trail the picture. Call with audio_lock held.
	void PruneAudioQueueLocked()
	{
		const double clock = ClockLocked();
		while (fifo.size() > 1)
		{
			const double dur = static_cast<double>(fifo.front().samples.size()) /
				(kChannels * kSampleRate);
			if (fifo.front().pts + dur >= clock - 0.75)
				break;
			fifo.pop_front();
		}
	}

	// Move decoded audio from the queue into the render buffer so the endpoint
	// always has something to play; the device buffer bounds how much can be
	// queued. Call with audio_lock held.
	void AudioPump()
	{
		if (!audio_client || !render_client)
			return;

		audio_client->GetCurrentPadding(&padded_frames);

		const UINT64 target = static_cast<UINT64>(0.25 * kSampleRate);
		while (!fifo.empty())
		{
			// Current queue depth is the device padding only: written_frames is a
			// cumulative counter, so (written - padded) grows without bound and
			// would wedge the pump permanently after ~250ms of audio.
			const UINT64 ahead = static_cast<UINT64>(padded_frames);
			if (ahead >= target)
				break;

			const UINT32 space = buffer_frames - padded_frames;
			if (space == 0)
				break;

			AudioChunk& chunk = fifo.front();
			if (chunk.samples.empty())
			{
				fifo.pop_front();
				continue;
			}

			if (!audio_pts_base_set)
			{
				audio_pts_base = std::max(0.0, chunk.pts);
				audio_pts_base_set = true;
			}

			const UINT32 frames = (std::min)(static_cast<UINT32>(chunk.samples.size() / kChannels), space);
			if (frames == 0)
				break;

			BYTE* dest = nullptr;
			if (FAILED(render_client->GetBuffer(frames, &dest)) || !dest)
				break;
			std::memcpy(dest, chunk.samples.data(), static_cast<size_t>(frames) * kChannels * 4);
			render_client->ReleaseBuffer(frames, 0);

			chunk.samples.erase(chunk.samples.begin(),
				chunk.samples.begin() + static_cast<std::ptrdiff_t>(frames * kChannels));
			written_frames += frames;
			padded_frames += frames;

			if (chunk.samples.empty())
				fifo.pop_front();
		}

		// Prime the render buffer before starting the client so a loop restart
		// does not click or underrun. The target is capped at the device buffer
		// size: if it were larger, the buffer would fill up, Start() would never
		// be reached, the device would never drain, and the master clock would
		// deadlock at zero (freezing the video).
		if (!audio_started)
		{
			const UINT64 prime_frames = (std::min)(static_cast<UINT64>(0.1 * kSampleRate),
				static_cast<UINT64>(buffer_frames));
			if (prime_frames > 0 && written_frames >= prime_frames)
			{
				if (SUCCEEDED(audio_client->Start()))
					audio_started = true;
				else
					DropAudioLocked(); // silent video: never stall on audio
			}
		}
	}

	double DurationSeconds() const
	{
		if (fmt && fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0)
			return static_cast<double>(fmt->duration) / static_cast<double>(AV_TIME_BASE);
		AVStream* vs = vstream >= 0 ? fmt->streams[vstream] : nullptr;
		if (vs && vs->duration != AV_NOPTS_VALUE && vs->duration > 0)
			return static_cast<double>(vs->duration) * av_q2d(vs->time_base);
		AVStream* as = astream >= 0 ? fmt->streams[astream] : nullptr;
		if (as && as->duration != AV_NOPTS_VALUE && as->duration > 0)
			return static_cast<double>(as->duration) * av_q2d(as->time_base);
		return 0.0;
	}

	void LoopReset()
	{
		F(avcodec_flush_buffers)(vcodec);
		if (acodec)
			F(avcodec_flush_buffers)(acodec);
		F(av_seek_frame)(fmt, vstream, 0, AVSEEK_FLAG_BACKWARD);

		EnterCriticalSection(&audio_lock);
		ReleaseAudio(); // fresh, silent buffer for the restart
		ResetClockAnchors();
		LeaveCriticalSection(&audio_lock);
		ClearVideoFrames();
	}

	// -- bounded open --------------------------------------------------------
	// Owned by the worker for the duration of OpenFile(), which is the only
	// place the deadline is read from.
	double open_deadline = 0.0;

	static int InterruptCb(void* opaque)
	{
		const auto* self = static_cast<const Impl*>(opaque);
		if (self->stop.load())
			return 1;
		const double deadline = self->open_deadline;
		if (deadline <= 0.0)
			return 0;
		LARGE_INTEGER now;
		QueryPerformanceCounter(&now);
		return now.QuadPart >= static_cast<LONGLONG>(deadline) ? 1 : 0;
	}

	bool WaitForVideoCapacity(double pts)
	{
		while (!stop.load())
		{
			EnterCriticalSection(&frame_lock);
			const bool queue_has_room = ready_frames.size() < kVideoQueueDepth;
			const bool clock_anchored = video_anchor_set;
			LeaveCriticalSection(&frame_lock);

			EnterCriticalSection(&audio_lock);
			const double clock = ClockLocked();
			AudioPump();
			LeaveCriticalSection(&audio_lock);

			if (queue_has_room && (!clock_anchored || pts <= clock + kDecodeAhead))
				return true;
			SleepMs(1);
		}
		return false;
	}

	void HandleVideoFrame(AVFrame* f, const AVFrame* timestamp_source = nullptr)
	{
		if (f->width <= 0 || f->height <= 0)
			return;

		const AVFrame* ts_frame = timestamp_source ? timestamp_source : f;
		int64_t ts = ts_frame->best_effort_timestamp;
		if (ts == AV_NOPTS_VALUE)
			ts = ts_frame->pts;
		double pts = 0.0;
		if (ts != AV_NOPTS_VALUE)
			pts = static_cast<double>(ts) * av_q2d(fmt->streams[vstream]->time_base);
		if (!WaitForVideoCapacity(pts))
			return;

		const enum AVPixelFormat src_fmt = static_cast<enum AVPixelFormat>(f->format);
		if (!sws || src_fmt != sws_src_fmt || f->width != sws_src_w || f->height != sws_src_h)
		{
			if (sws)
				F(sws_freeContext)(sws);
			src_w = f->width;
			src_h = f->height;
			const double scale = (std::max)(static_cast<double>(kFrameW) / src_w,
				static_cast<double>(kFrameH) / src_h);
			crop_w = (std::max)(2, static_cast<int>(kFrameW / scale)) & ~1;
			crop_h = (std::max)(2, static_cast<int>(kFrameH / scale)) & ~1;
			crop_w = (std::min)(crop_w, src_w & ~1);
			crop_h = (std::min)(crop_h, src_h & ~1);
			crop_x = ((src_w - crop_w) / 2) & ~1;
			crop_y = ((src_h - crop_h) / 2) & ~1;
			sws = F(sws_getContext)(crop_w, crop_h, src_fmt, kFrameW, kFrameH, AV_PIX_FMT_BGRA,
				SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
			sws_src_fmt = src_fmt;
			sws_src_w = src_w;
			sws_src_h = src_h;
			if (!sws)
				return;
		}

		// Cover-crop the source rectangle straight into the 890x500 BGRA
		// line buffer (single sws_scale pass through source offsets).
		const AVPixFmtDescriptor* desc = F(av_pix_fmt_desc_get)(src_fmt);
		int hshift = 0;
		int vshift = 0;
		if (desc)
			F(av_pix_fmt_get_chroma_sub_sample)(src_fmt, &hshift, &vshift);

		const uint8_t* src_data[4] = {};
		int src_linesize[4] = {};
		for (int i = 0; i < 4; ++i)
		{
			src_linesize[i] = f->linesize[i];
			if (!f->data[i])
				continue;
			const int plane = desc && i < desc->nb_components ? desc->comp[i].plane : i;
			const int x_shift = plane == 1 || plane == 2 ? hshift : 0;
			const int y_shift = plane == 1 || plane == 2 ? vshift : 0;
			const int step = desc && i < desc->nb_components ? desc->comp[i].step : 1;
			src_data[i] = f->data[i] + (crop_y >> y_shift) * f->linesize[i] + (crop_x >> x_shift) * step;
		}

		uint8_t* dst_data[4] = { line_bgra.data(), nullptr, nullptr, nullptr };
		const int dst_linesize[4] = { kFrameW * 4, 0, 0, 0 };
		const int scale_ret = F(sws_scale)(sws, src_data, src_linesize, 0, crop_h, dst_data, dst_linesize);
		if (scale_ret <= 0)
			return; // nothing was written: do not publish a stale/empty buffer
		EnterCriticalSection(&frame_lock);
		if (!video_anchor_set)
		{
			video_anchor_set = true;
			// Anchor the master (wall) clock to stream time so playback runs at
			// real time with or without audio. Set the anchor BEFORE resetting
			// the time origin: qpc_clock_anchor is the stream time at the new
			// origin, so the clock is exactly `pts` right now and advances at
			// 1x from here.
			EnterCriticalSection(&audio_lock);
			QueryPerformanceCounter(&qpc_time_anchor);
			qpc_clock_anchor = pts;
			LeaveCriticalSection(&audio_lock);
		}
		VideoFrame published;
		published.pts = pts;
		published.bgra.swap(line_bgra);
		ready_frames.push_back(std::move(published));
		if (!free_frame_buffers.empty())
		{
			line_bgra.swap(free_frame_buffers.back());
			free_frame_buffers.pop_back();
		}
		LeaveCriticalSection(&frame_lock);
	}

	void HandleAudioFrame(AVFrame* f)
	{
		// The audio client is created lazily (also covers loop restarts).
		EnterCriticalSection(&audio_lock);
		if (has_audio && !audio_client)
		{
			if (!InitAudio())
			{
				has_audio = false; // silent video is still fine
				LeaveCriticalSection(&audio_lock);
				return;
			}
		}
		if (!has_audio || !audio_client)
		{
			LeaveCriticalSection(&audio_lock);
			return;
		}
		LeaveCriticalSection(&audio_lock);

		const double delay = static_cast<double>(F(swr_get_delay)(swr, acodec->sample_rate));
		const double estimate = delay + std::ceil(static_cast<double>(f->nb_samples) * kSampleRate /
			static_cast<double>(std::max(acodec->sample_rate, 1)));
		const int out_samples = (std::max)(1, static_cast<int>(estimate + 0.5));

		const size_t needed = static_cast<size_t>(out_samples) * kChannels * sizeof(float);
		if (audio_scratch.size() < needed)
			audio_scratch.resize(needed);

		uint8_t* out_data = audio_scratch.data();
		uint8_t** frame_data = f->extended_data ? f->extended_data : f->data;
		const uint8_t** input = const_cast<const uint8_t**>(frame_data);
		const int converted = F(swr_convert)(swr, &out_data, out_samples, input, f->nb_samples);
		if (converted <= 0)
			return;

		int64_t ts = f->best_effort_timestamp;
		if (ts == AV_NOPTS_VALUE)
			ts = f->pts;
		double pts = 0.0;
		if (ts != AV_NOPTS_VALUE)
			pts = static_cast<double>(ts) * av_q2d(fmt->streams[astream]->time_base);

		AudioChunk chunk;
		chunk.pts = pts;
		const float* samples = reinterpret_cast<const float*>(audio_scratch.data());
		chunk.samples.assign(samples, samples + static_cast<size_t>(converted) * kChannels);

		EnterCriticalSection(&audio_lock);
		fifo.push_back(std::move(chunk));
		PruneAudioQueueLocked();
		AudioPump();
		LeaveCriticalSection(&audio_lock);
	}

	// ----------------------------------------------------------------- worker
	void FreeStreams()
	{
		if (swr)
			F(swr_free)(&swr);
		if (sws)
			F(sws_freeContext)(sws);
		if (frame)
			F(av_frame_free)(&frame);
		if (transfer_frame)
			F(av_frame_free)(&transfer_frame);
		if (packet)
			F(av_packet_free)(&packet);
		if (acodec)
			F(avcodec_free_context)(&acodec);
		if (vcodec)
			F(avcodec_free_context)(&vcodec);
		if (fmt)
			F(avformat_close_input)(&fmt);
		swr = nullptr;
		sws = nullptr;
		frame = nullptr;
		transfer_frame = nullptr;
		packet = nullptr;
		acodec = nullptr;
		vcodec = nullptr;
		hw_pix_fmt = AV_PIX_FMT_NONE;
		sws_src_fmt = AV_PIX_FMT_NONE;
		sws_src_w = sws_src_h = 0;
		using_hw_decode = false;
		fmt = nullptr;
		vstream = -1;
		astream = -1;
		has_audio = false;
	}

	void Worker()
	{
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);

		std::string open_error;
		if (!LoadFns())
		{
			open_error = "FFmpeg libraries not found";
		}
		else
		{
			// Arm the probe deadline only once the FFmpeg entry points exist:
			// the interrupt callback compares raw performance counters.
			LARGE_INTEGER freq;
			LARGE_INTEGER now;
			QueryPerformanceFrequency(&freq);
			QueryPerformanceCounter(&now);
			open_deadline = static_cast<double>(now.QuadPart) +
				static_cast<double>(freq.QuadPart) * (kOpenTimeoutMs / 1000.0);

			if (!OpenFile(path, open_error) && open_error.empty())
				open_error = "Could not open the video file";
		}
		open_deadline = 0.0;

		if (!open_error.empty())
		{
			FreeStreams();
			EnterCriticalSection(&audio_lock);
			ReleaseAudio();
			ResetClockAnchors();
			LeaveCriticalSection(&audio_lock);
			SetState(State::Failed, open_error);
			CoUninitialize();
			return;
		}

		SetState(State::Playing, std::string());

		while (!stop.load())
		{
			const int read = F(av_read_frame)(fmt, packet);
			if (read == AVERROR_EOF)
			{
				const double duration = DurationSeconds();
				// Let the tail of the clip play out before looping. The wall
				// clock normally reaches the container duration on its own, but
				// a wall-clock cap guarantees the loop always restarts even if
				// the clip's timestamps disagree with its duration.
				const double tail_deadline = NowQpcSeconds() + 1.5;
				while (!stop.load() && duration > 0.0)
				{
					EnterCriticalSection(&audio_lock);
					const double now_clock = ClockLocked();
					LeaveCriticalSection(&audio_lock);
					if (now_clock >= duration - 0.04)
						break;
					if (NowQpcSeconds() >= tail_deadline)
						break;
					SleepMs(5);
				}
				if (stop.load())
					break;
				LoopReset(); // re-enter the loop with fresh state
				continue;
			}
			if (read < 0)
				break; // non-EOF read failure: end quietly

			if (packet->stream_index == vstream)
			{
				if (F(avcodec_send_packet)(vcodec, packet) == 0)
				{
					while (F(avcodec_receive_frame)(vcodec, frame) == 0)
					{
						if (using_hw_decode && frame->format == hw_pix_fmt)
						{
							F(av_frame_unref)(transfer_frame);
							if (F(av_hwframe_transfer_data)(transfer_frame, frame, 0) >= 0)
								HandleVideoFrame(transfer_frame, frame);
							F(av_frame_unref)(transfer_frame);
						}
						else
						{
							HandleVideoFrame(frame);
						}
					}
				}
				F(av_frame_unref)(frame);
			}
			else if (packet->stream_index == astream && acodec)
			{
				if (F(avcodec_send_packet)(acodec, packet) == 0)
				{
					while (F(avcodec_receive_frame)(acodec, frame) == 0)
						HandleAudioFrame(frame);
				}
				F(av_frame_unref)(frame);
			}

			F(av_packet_unref)(packet);

			EnterCriticalSection(&audio_lock);
			if (has_audio && audio_client)
				AudioPump();
			LeaveCriticalSection(&audio_lock);
		}

		// -- teardown -------------------------------------------------------
		EnterCriticalSection(&audio_lock);
		ReleaseAudio();
		LeaveCriticalSection(&audio_lock);

		FreeStreams();

		EnterCriticalSection(&audio_lock);
		ResetClockAnchors();
		LeaveCriticalSection(&audio_lock);

		if (!stop.load())
			SetState(State::Failed, "video playback stopped unexpectedly");

		CoUninitialize();
	}

	static DWORD WINAPI ThreadProc(LPVOID param)
	{
		static_cast<Impl*>(param)->Worker();
		return 0;
	}

#else // !SEL_HAS_FFMPEG
	// No FFmpeg: the player stays Idle/Failed and never publishes frames.
#endif // SEL_HAS_FFMPEG
};

VideoPlayer::VideoPlayer()
{
	impl_ = new Impl();
}

VideoPlayer::~VideoPlayer()
{
	Stop();
	delete impl_;
	impl_ = nullptr;
}

void VideoPlayer::Start(const std::string& path, bool sound)
{
	Stop();
	impl_->path = path;
	impl_->sound_on = sound;
	impl_->stop.store(false);
	impl_->SetState(State::Starting, std::string());

#ifdef SEL_HAS_FFMPEG
	impl_->ClearVideoFrames();
	impl_->thread = CreateThread(nullptr, 0, &Impl::ThreadProc, impl_, 0, nullptr);
#else
	impl_->SetState(State::Failed, "FFmpeg support is not built in");
#endif
}

void VideoPlayer::Stop()
{
	if (!impl_)
		return;
	impl_->stop.store(true);
	if (impl_->thread)
	{
		// The FFmpeg interrupt callback makes blocked demux reads observe stop.
		// Wait for the worker to release its decoder/audio resources before the
		// owning VideoPlayer can be destroyed.
		WaitForSingleObject(impl_->thread, INFINITE);
		CloseHandle(impl_->thread);
		impl_->thread = nullptr;
	}
	impl_->SetState(State::Idle, std::string());
}

void VideoPlayer::SetSoundEnabled(bool sound)
{
	if (!impl_)
		return;
	impl_->sound_on = sound;
#ifdef SEL_HAS_FFMPEG
	EnterCriticalSection(&impl_->audio_lock);
	if (impl_->audio_volume)
		impl_->audio_volume->SetMute(!sound, nullptr);
	LeaveCriticalSection(&impl_->audio_lock);
#endif
}

VideoPlayer::State VideoPlayer::GetState() const
{
	if (!impl_)
		return State::Failed;
	EnterCriticalSection(&impl_->state_lock);
	const State state = impl_->state;
	LeaveCriticalSection(&impl_->state_lock);
	return state;
}

bool VideoPlayer::HasAudio() const
{
	if (!impl_)
		return false;
#ifdef SEL_HAS_FFMPEG
	EnterCriticalSection(&impl_->audio_lock);
	const bool has = impl_->has_audio;
	LeaveCriticalSection(&impl_->audio_lock);
	return has;
#else
	return false;
#endif
}

std::string VideoPlayer::GetError() const
{
	if (!impl_)
		return "unknown error";
	EnterCriticalSection(&impl_->state_lock);
	const std::string error = impl_->error;
	LeaveCriticalSection(&impl_->state_lock);
	return error;
}

double VideoPlayer::GetClock() const
{
	if (!impl_)
		return 0.0;
#ifdef SEL_HAS_FFMPEG
	EnterCriticalSection(&impl_->audio_lock);
	const double clock = impl_->ClockLocked();
	LeaveCriticalSection(&impl_->audio_lock);
	return clock;
#else
	return 0.0;
#endif
}

bool VideoPlayer::PollFrame(double clock_seconds, unsigned char* out_bgra)
{
	if (!impl_ || !out_bgra)
		return false;

	bool copied = false;
	EnterCriticalSection(&impl_->frame_lock);
	const double deadline = clock_seconds + kPaceAhead;
	while (impl_->ready_frames.size() > 1 && impl_->ready_frames[1].pts <= deadline)
	{
		impl_->free_frame_buffers.push_back(std::move(impl_->ready_frames.front().bgra));
		impl_->ready_frames.pop_front();
	}
	if (!impl_->ready_frames.empty() && impl_->ready_frames.front().pts <= deadline &&
		impl_->ready_frames.front().bgra.size() >= kFrameBytes)
	{
		std::memcpy(out_bgra, impl_->ready_frames.front().bgra.data(), kFrameBytes);
		impl_->free_frame_buffers.push_back(std::move(impl_->ready_frames.front().bgra));
		impl_->ready_frames.pop_front();
		copied = true;
	}
	LeaveCriticalSection(&impl_->frame_lock);

	if (copied)
	{
		presented_++;
		return true;
	}
	return false;
}

} // namespace se
