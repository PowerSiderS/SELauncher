/*
 * VideoPlayer.h
 *
 * Plays a video (MP4 etc.) as a full-window backdrop for the launcher.
 *
 * FFmpeg (shipped as LGPL shared DLLs in the SELauncher folder) decodes
 * frames and audio on a dedicated worker thread; the launcher polls ready
 * 890x500 BGRA frames from its render loop and pushes them into the D3D11
 * renderer. The clip loops forever and the picture is cover-cropped so any
 * source resolution/aspect fills the window without distortion.
 *
 * The FFmpeg DLLs are loaded explicitly with LoadLibraryW at startup, so a
 * missing, wrong-arch or incompatible install merely reports a failure - the
 * launcher keeps running with the photo background.
 */
#pragma once

#include <string>

namespace se {

// Size of the backdrop frames the video player hands to the renderer. Both sides
// of the handoff (the player's scaler and the renderer's dynamic texture) must
// agree exactly, so the values live here rather than being duplicated.
constexpr int kVideoFrameWidth = 890;
constexpr int kVideoFrameHeight = 500;

class VideoPlayer {
public:
	VideoPlayer();
	~VideoPlayer();

	enum class State { Idle, Starting, Playing, Failed };

	// Opens `path` and starts decoding (never blocks: the worker thread boots
	// asynchronously). `sound` enables audio output. Safe to call again to
	// switch files or to run after Stop().
	void Start(const std::string& path, bool sound);

	// Stops decoding and releases everything. Idempotent; also called by the
	// destructor.
	void Stop();

	// Enables/disables audio on the live session (no restart needed).
	void SetSoundEnabled(bool sound);

	State GetState() const;
	bool HasAudio() const;
	std::string GetError() const;

	// Master playback clock in seconds, 0-based per loop. Used to pace the
	// presented frames; derived from the WASAPI position when audio plays,
	// otherwise from a monotonic clock anchored to the first video frame.
	double GetClock() const;

	// Copies the newest ready frame that is due to be displayed into
	// `out_bgra` (890*500*4 bytes, tightly packed). Returns true only when a
	// *new* frame was copied. `clock_seconds` is the value GetClock() returned
	// for the current frame.
	bool PollFrame(double clock_seconds, unsigned char* out_bgra);

	// Number of frames handed to the launcher (diagnostics / testing).
	unsigned long long PresentedFrames() const { return presented_; }

private:
	struct Impl;
	Impl* impl_ = nullptr;
	unsigned long long presented_ = 0; // written only by PollFrame (render thread)
};

} // namespace se