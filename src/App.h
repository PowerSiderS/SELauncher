/*
 * App.h
 *
 * Owns all launcher behaviour: tab navigation, the emulated update flow,
 * settings editing and starting the game. It is the single RmlUi event
 * listener, so dynamic content (update rows, settings segments) can be
 * rebuilt freely without re-wiring handlers.
 */
#pragma once

#include <windows.h>

#include <cstddef>
#include <string>
#include <vector>

#include <RmlUi/Core/EventListener.h>

#include "Config.h"
#include "Launch.h"
#include "Localization.h"
#include "Updates.h"
#include "VideoPlayer.h"

class RenderInterface_D3D11;

namespace Rml {
class Element;
class ElementDocument;
class Event;
class ElementFormControl;
} // namespace Rml

namespace se {

class App : public Rml::EventListener {
public:
	App(HWND window, Rml::ElementDocument* document, RenderInterface_D3D11* render_interface);
	~App() override;

	// Loads configuration and catalogue, builds the initial UI and starts the
	// boot-time update check.
	void Start();

	// Advances the emulated check/download and watches the running game.
	void Update(double delta_seconds);

	void ProcessEvent(Rml::Event& event) override;

private:
	// -- UI helpers ---------------------------------------------------------
	Rml::Element* Find(const char* id) const;
	void SetText(const char* id, const std::string& text);
	void ShowTab(const std::string& tab);
	void SetBusy(bool busy);
	void SetProgress(double fraction);
	void HideProgress();
	void SetDownloadHud(bool on);
	void RefreshDownloadHud(int percent, double speed_mb);
	void ShowTooltip(const std::string& text, const std::string& anchor_id);
	void HideTooltip();

	// -- language / status --------------------------------------------------
	const UiStrings& T() const { return StringsFor(ui_lang_); }
	void ApplyLanguage();
	void RefreshStatus();
	void RefreshPlay();

	enum class StatusKind { Preparing, CheckLauncher, CheckGame, Downloading, UpToDate, UpdatesFailed, Saved, Launching, GameRunning, Custom };
	void SetStatus(StatusKind kind, const std::string& detail = std::string(), const std::string& tone = "busy");

	enum class PlayState { Disabled, Ready, Launching };
	void SetPlayEnabled(bool enabled);

	void RefreshHome();
	void RefreshUpdates();
	void RebuildGroups();
	void RefreshUpdateDetail();
	void RefreshVersionLabel();

	void EnterSettings();
	void BuildSettingsSegments();
	void UpdateSettingsHighlights();
	void SyncInputsFromDraft();
	void SyncSettingsInputs();
	void ApplyCustomResolutionState();
	void UpdateBackgroundControls();

	// -- background video -----------------------------------------------------
	std::string ResolveVideoPath(const std::string& path) const;
	void SetVideoClass(bool on);
	/** Starts/stops the looping video from a mode+path+sound triple. */
	void SetVideoBackground(bool enable, const std::string& path, bool sound);
	/** Applies the saved background settings (boot + after Save). */
	void ApplyBackgroundFromConfig();
	/** Live-applies the settings-tab draft (segments/toggles/path). */
	void PreviewBackgroundFromDraft();
	/** Advances the player and feeds new frames to the renderer. */
	void TickVideo(double delta_seconds);
	/** Hides the UI while video mode has no frame to show yet. */
	void SetVideoLoadingClass(bool on);
	/** Puts the launcher back on screen and reports why the video gave up. */
	void FailVideo(const std::string& message);

	// -- update flow --------------------------------------------------------
	enum class Phase { CheckingLauncher, CheckingGame, Downloading, Launching, Idle };

	void BeginCheck();
	void TickCheck(double delta_seconds);
	void BuildDownloadQueue();
	void StartNextDownload();
	void BeginDownload(std::size_t entry_index);
	void TickDownload(double delta_seconds);
	void FinishDownload();
	void FinishBoot();

	void RefreshAvailability();
	bool IsAvailable(const UpdateEntry& entry) const;
	// "NEW" badge logic: an available entry whose notes have not been opened yet.
	std::string SeenKey(const UpdateEntry& entry) const;
	bool HasNew(const UpdateEntry& entry) const;
	const std::string& InstalledVersion(const UpdateEntry& entry) const;
	std::size_t LatestIndex(bool launcher) const;

	// -- actions ------------------------------------------------------------
	void OnClick(const std::string& id);
	void OnPlay();
	void BeginLaunch();
	void TickLaunch(double delta_seconds);
	void OnSaveSettings();
	void OnFabricateUpdate();

	void PollGame();

	// -- bottom-left animated phase line --------------------------------
	void ShowPhase(const std::string& base, const std::string& suffix);
	void HidePhase();
	void TickPhase(double delta_seconds);
	void RefreshPhaseText();

	// -- custom smooth text caret ----------------------------------------
	void ShowCaret(const std::string& input_id, int index);
	void HideCaret();
	void TickCaret(double delta_seconds);
	void PlaceCaretFromMouse(const std::string& input_id, float mouse_x);

	std::string ReadInput(const char* id) const;
	void WriteInput(const char* id, const std::string& value);

	// -- state --------------------------------------------------------------
	HWND window_ = nullptr;
	Rml::ElementDocument* document_ = nullptr;
	RenderInterface_D3D11* render_ = nullptr;

	Config config_;
	Config draft_; // working copy shown on the Settings tab
	UpdateDatabase database_;
	GameLauncher game_;

	std::string data_dir_;
	std::string config_path_;
	std::string database_path_;

	std::string ui_lang_ = "english";

	std::vector<std::size_t> order_; // database indices, newest first

	struct DateGroup {
		std::string date;
		std::vector<std::size_t> entries; // database indices sharing the date
	};
	std::vector<DateGroup> groups_;
	std::size_t selected_ = 0; // index into groups_

	Phase phase_ = Phase::Idle;
	double phase_timer_ = 0.0;
	double download_duration_ = 1.0;
	double launch_duration_ = 1.8;
	std::size_t download_entry_ = 0;
	std::vector<std::size_t> queue_; // database indices queued for install

	StatusKind status_kind_ = StatusKind::Preparing;
	std::string status_detail_;
	std::string status_tone_ = "busy";
	PlayState play_state_ = PlayState::Disabled;

	// Animated phase line shown bottom-left while checking/downloading.
	bool phase_anim_active_ = false;
	std::string phase_anim_base_;
	std::string phase_anim_suffix_;
	double phase_anim_timer_ = 0.0;
	int phase_anim_dots_ = 1;

	// Custom smooth caret for the resolution fields.
	std::string caret_input_;   // focused res input id, empty while hidden
	std::string caret_element_; // matching caret overlay id
	int caret_index_ = 0;
	float caret_left_target_ = 0.f;
	float caret_left_current_ = 0.f;
	bool caret_snap_ = true;

	bool launcher_update_available_ = false;
	bool game_update_available_ = false;
	bool game_running_ = false;

	// Background video state.
	VideoPlayer video_player_;
	std::vector<unsigned char> video_staging_; // 890x500 BGRA
	std::string resolved_video_path_;          // absolute path of the active clip
	bool video_active_ = false;                // player Playing + class applied
	bool video_frame_shown_ = false;           // a backdrop frame reached the renderer
	bool video_loading_ = false;               // UI hidden until that first frame
	// Wall-clock deadline for the first frame. The player's own timeout only
	// bounds opening the container; a clip that opens cleanly but never yields
	// a picture (audio-only, damaged stream, pathological codec) would leave
	// the UI hidden forever, so the wait is capped here as well.
	double video_first_frame_deadline_ = 0.0;
	bool video_failure_reported_ = false;      // one-time fallback message
	// The background intent currently applied (so redundant restarts no-op).
	bool applied_bg_enable_ = false;
	std::string applied_bg_path_;
	bool applied_bg_sound_ = true;
};

} // namespace se
