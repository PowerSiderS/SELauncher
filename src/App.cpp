/*
 * App.cpp
 */
#include "App.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/ElementUtilities.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>

#include "Platform.h"
#include "Assets.h"
#include "Json.h"
#include "LauncherNotes.h"
#include "RenderInterface_D3D11.h"
#include "Updater.h"

#pragma comment(lib, "shell32.lib")

namespace se {

namespace {

const wchar_t* kDiscordUrl = L"https://discord.com/invite/CdvZnaDbmd";
const wchar_t* kTelegramUrl = L"https://t.me/powersiders";

struct Resolution {
	int width;
	int height;
};
const Resolution kResolutions[] = {
	{ 1280, 720 }, { 1366, 768 }, { 1440, 900 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 },
};

const int kDxLevels[] = { 80, 81, 90, 95 };

// Resolution applied when custom resolution is switched off and the current
// dimensions do not line up with a preset.
const Resolution kDefaultResolution = { 1440, 900 };

// How long video mode may hide the launcher UI waiting for the first frame.
// Covers opening the container plus the first decode. Must stay above the
// worker's own open timeout (kOpenTimeoutMs in VideoPlayer.cpp) so a file the
// player is still legitimately opening is not killed from here first: the
// worker reports the precise failure, this cap only catches a worker that
// stalls past it or a clip that opens but never yields a picture.
constexpr double kFirstFrameTimeoutSeconds = 20.0;

bool StartsWith(const std::string& text, const char* prefix)
{
	const std::size_t length = std::strlen(prefix);
	return text.size() >= length && text.compare(0, length, prefix) == 0;
}

bool IsResolution(const Config& config, const Resolution& resolution)
{
	return config.width == resolution.width && config.height == resolution.height;
}

// Any element whose id matches one of these prefixes is clickable and arrives
// at the single document-level listener.
const char* kActionPrefixes[] = { "btn-", "tab-", "link-", "res-", "dx-", "lang-", "toggle-", "upd-", "bg-" };

bool IsActionId(const std::string& id)
{
	for (const char* prefix : kActionPrefixes)
	{
		if (StartsWith(id, prefix))
			return true;
	}
	return false;
}

} // namespace

App::App(HWND window, Rml::ElementDocument* document, RenderInterface_D3D11* render_interface)
	: window_(window), document_(document), render_(render_interface)
{
	data_dir_ = JoinPath(ExeDirectory(), "SELauncher");
	config_path_ = JoinPath(data_dir_, "launcher_config.json");
	database_path_ = JoinPath(data_dir_, "updates.json");

	// A launcher self-update is assembled in this staging folder, then copied
	// over the live install by a script that runs after this process exits.
	stage_dir_ = JoinPath(data_dir_, "update");
	stage_state_path_ = JoinPath(stage_dir_, "state.json");
	stage_marker_path_ = JoinPath(stage_dir_, ".swap_ok");

	video_staging_.assign(static_cast<std::size_t>(890) * 500 * 4, 0);
}

App::~App()
{
	video_player_.Stop();
	if (resolved_video_embedded_ && !resolved_video_path_.empty())
		DeleteFileW(ToWide(resolved_video_path_).c_str());
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------
void App::Start()
{
	EnsureDirectory(data_dir_);

	config_ = Config::Load(config_path_);
	config_.Save(config_path_); // materialise defaults on first run

	// A finished launcher self-update leaves a marker naming the version now on
	// disk; adopt it before the boot check so it does not update us twice.
	ReconcileLauncherSwap(stage_marker_path_);

	ui_lang_ = config_.language;

	database_.Load(database_path_);
	order_ = database_.OrderNewestFirst();
	selected_ = 0;

	document_->AddEventListener("click", this, false);
	document_->AddEventListener("change", this, false);
	document_->AddEventListener("mouseover", this, false);
	document_->AddEventListener("mouseout", this, false);
	// Capture phase: the text-input widget listens for keys and typed text in
	// capture too, so we run before it to veto characters the resolution fields
	// should reject (typed text arrives as "textinput", not keydown).
	document_->AddEventListener("keydown", this, true);
	document_->AddEventListener("textinput", this, true);

	// Focus and blur do not bubble, so listen directly on the resolution fields
	// to drive the custom caret overlay.
	for (const char* id : { "input-width", "input-height" })
	{
		if (Rml::Element* element = document_->GetElementById(id))
		{
			element->AddEventListener("focus", this, false);
			element->AddEventListener("blur", this, false);
		}
	}

	RefreshAvailability();
	ApplyLanguage();
	EnterSettings();
	ShowTab("home");
	ApplyBackgroundFromConfig();

	// The boot sequence checks for launcher updates, then game files, and
	// installs whatever it finds before the game can be started.
	BeginCheck();
}

void App::Update(double delta_seconds)
{
	// Video first: PollFrame() latches the newest due frame, so the sooner it
	// runs in the frame the smaller the chance that a frame which just became
	// due is missed and the picture falls behind the sound. The phase line and
	// caret rebuild RmlUi DOM below, which costs far more than this.
	TickVideo(delta_seconds);

	if (phase_ == Phase::CheckingLauncher || phase_ == Phase::CheckingGame || phase_ == Phase::Downloading)
		TickCheck(delta_seconds);
	else if (phase_ == Phase::Launching)
		TickLaunch(delta_seconds);

	TickPhase(delta_seconds);
	TickCaret(delta_seconds);

	PollGame();
}

void App::ProcessEvent(Rml::Event& event)
{
	const Rml::String type = event.GetType();

	if (type == "click")
	{
		Rml::Element* element = event.GetTargetElement();
		// Place the text caret for the resolution fields (the click may land on
		// an internal render element, so walk up to find the field).
		for (Rml::Element* walk = element; walk; walk = walk->GetParentNode())
		{
			const Rml::String walk_id = walk->GetId();
			if (walk_id == "input-width" || walk_id == "input-height")
			{
				if (!walk->IsClassSet("disabled"))
					PlaceCaretFromMouse(walk_id, event.GetParameter<float>("mouse_x", 0));
				break;
			}
		}
		while (element)
		{
			const Rml::String id = element->GetId();
			if (!id.empty() && IsActionId(id))
			{
				OnClick(id);
				return;
			}
			element = element->GetParentNode();
		}
	}
	else if (type == "focus")
	{
		Rml::Element* element = event.GetTargetElement();
		if (element)
		{
			const Rml::String id = element->GetId();
			if (id == "input-width" || id == "input-height")
				ShowCaret(id, -1); // caret at the end, click re-places it
		}
	}
	else if (type == "blur")
	{
		Rml::Element* element = event.GetTargetElement();
		if (element)
		{
			const Rml::String id = element->GetId();
			if (id == "input-width" || id == "input-height")
				HideCaret();
		}
	}
	else if (type == "change")
	{
		Rml::Element* element = event.GetTargetElement();
		if (!element)
			return;
		const Rml::String id = element->GetId();
		if (id == "input-width" || id == "input-height")
		{
			// Keep only digits, at most four, in case one slipped past the filter
			// (for example through a paste).
			const std::string value = ReadInput(id.c_str());
			std::string digits;
			for (const char c : value)
			{
				if (c >= '0' && c <= '9')
					digits += c;
			}
			if (digits.size() > 4)
				digits.resize(4);
			if (digits != value)
				WriteInput(id.c_str(), digits);
			SyncSettingsInputs();
		}
		else if (id == "input-extra")
		{
			SyncSettingsInputs();
		}
	}
	else if (type == "mouseover")
	{
		Rml::Element* element = event.GetTargetElement();
		while (element)
		{
			const Rml::String id = element->GetId();
			if (id == "link-discord")
			{
				ShowTooltip(T().tip_discord, id);
				return;
			}
			if (id == "link-telegram")
			{
				ShowTooltip(T().tip_telegram, id);
				return;
			}
			element = element->GetParentNode();
		}
		HideTooltip();
	}
	else if (type == "mouseout")
	{
		Rml::Element* element = event.GetTargetElement();
		while (element)
		{
			const Rml::String id = element->GetId();
			if (id == "link-discord" || id == "link-telegram")
			{
				HideTooltip();
				return;
			}
			element = element->GetParentNode();
		}
	}
	else if (type == "keydown")
	{
		const int key = event.GetParameter<int>("key_identifier", 0);
		const bool ctrl = event.GetParameter<int>("ctrl_key", 0) > 0;
		const bool shift = event.GetParameter<int>("shift_key", 0) > 0;

		// The resolution fields accept digits only. Veto any other character
		// before the text widget (also listening in the capture phase) sees it.
		if (Rml::Element* target = event.GetTargetElement())
		{
			const Rml::String id = target->GetId();
			if (id == "input-width" || id == "input-height")
			{
				const bool digit = key >= Rml::Input::KI_0 && key <= Rml::Input::KI_9;
				const bool editing = key == Rml::Input::KI_BACK || key == Rml::Input::KI_DELETE ||
					key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT ||
					key == Rml::Input::KI_HOME || key == Rml::Input::KI_END ||
					key == Rml::Input::KI_TAB || key == Rml::Input::KI_RETURN;
				if (!digit && !editing)
				{
					event.StopPropagation();
					return;
				}

				// Predict where the widget cursor will land for the keys we
				// allow, so the custom caret can glide there as text is typed
				// or removed. The next frame re-syncs against the real value.
				if (!target->IsClassSet("disabled"))
				{
					caret_input_ = id;
					caret_element_ = (id == "input-width") ? "caret-width" : "caret-height";
					const Rml::String value = ReadInput(id.c_str());
					const int len = static_cast<int>(value.size());
					if (digit)
						caret_index_ = (std::min)(caret_index_ + 1, len + 1);
					else if (key == Rml::Input::KI_BACK)
						caret_index_ = (std::max)(0, caret_index_ - 1);
					else if (key == Rml::Input::KI_DELETE)
						caret_index_ = (std::min)(caret_index_, (std::max)(0, len - 1));
					else if (key == Rml::Input::KI_LEFT)
						caret_index_ = (std::max)(0, caret_index_ - 1);
					else if (key == Rml::Input::KI_RIGHT)
						caret_index_ = (std::min)(caret_index_ + 1, len);
					else if (key == Rml::Input::KI_HOME)
						caret_index_ = 0;
					else if (key == Rml::Input::KI_END)
						caret_index_ = len;
				}
			}
		}

		// Hidden developer trigger: Ctrl+Shift+U fabricates an update so the
		// automatic install flow can be exercised without visible controls.
		if (key == Rml::Input::KI_U && ctrl && shift)
			OnFabricateUpdate();
	}
	else if (type == "textinput")
	{
		// Typed characters arrive here (WM_CHAR -> ProcessTextInput), not as
		// keydown. The text widget listens for this in capture on the input
		// itself, so a document-level capture listener vetoes non-digits first.
		Rml::Element* element = event.GetTargetElement();
		if (!element)
			return;
		const Rml::String id = element->GetId();
		if (id != "input-width" && id != "input-height")
			return;

		if (element->IsClassSet("disabled"))
		{
			event.StopPropagation();
			return;
		}

		const Rml::String text = event.GetParameter<Rml::String>("text", "");
		bool all_digits = !text.empty();
		for (const char ch : text)
		{
			if (ch < '0' || ch > '9')
			{
				all_digits = false;
				break;
			}
		}
		if (!all_digits)
		{
			event.StopPropagation();
			return;
		}

		// Digits only: predict where the widget cursor will land and let the
		// custom caret glide there as the text is inserted.
		caret_input_ = id;
		caret_element_ = (id == "input-width") ? "caret-width" : "caret-height";
		caret_index_ += static_cast<int>(text.size());
	}
}

// ---------------------------------------------------------------------------
// Click dispatch
// ---------------------------------------------------------------------------
void App::OnClick(const std::string& id)
{
	if (id == "btn-close")
	{
		PostMessageW(window_, WM_CLOSE, 0, 0);
	}
	else if (id == "btn-min")
	{
		ShowWindow(window_, SW_MINIMIZE);
	}
	else if (id == "btn-play")
	{
		if (phase_ == Phase::Idle)
			OnPlay();
	}
	else if (id == "tab-home" || id == "tab-updates" || id == "tab-settings")
	{
		ShowTab(id.substr(4));
	}
	else if (id == "link-discord")
	{
		ShellExecuteW(window_, L"open", kDiscordUrl, nullptr, nullptr, SW_SHOWNORMAL);
	}
	else if (id == "link-telegram")
	{
		ShellExecuteW(window_, L"open", kTelegramUrl, nullptr, nullptr, SW_SHOWNORMAL);
	}
	else if (id == "btn-save")
	{
		OnSaveSettings();
	}
	else if (id == "btn-browse-gdir")
	{
		// Let the user move the install folder after the first run; the change
		// is staged in the settings draft and committed by Save changes.
		std::string picked;
		if (PickFolder(T().setup_folder_label, draft_.game_dir, picked))
		{
			draft_.game_dir = picked;
			SetText("settings-game-dir", draft_.game_dir);
		}
	}
	else if (StartsWith(id, "upd-"))
	{
		const std::size_t index = static_cast<std::size_t>(std::atoi(id.c_str() + 4));
		if (index < groups_.size())
		{
			// Update the selection in place: rebuilding the list here would
			// destroy the very element whose click we are handling.
			for (std::size_t i = 0; i < groups_.size(); ++i)
			{
				if (Rml::Element* row = Find(("upd-" + std::to_string(i)).c_str()))
					row->SetClass("sel", i == index);
			}
			selected_ = index;

			// Opening a date's notes clears its "NEW" badge for good. Every
			// entry in the group counts, installed or not: updates land
			// automatically, so "unread" is the only thing left to track.
			bool changed = false;
			for (const std::size_t entry_index : groups_[index].entries)
			{
				const UpdateEntry& entry = database_.Entries()[entry_index];
				const std::string key = SeenKey(entry);
				if (std::find(config_.seen_updates.begin(), config_.seen_updates.end(), key) == config_.seen_updates.end())
				{
					config_.seen_updates.push_back(key);
					changed = true;
				}
			}
			if (changed)
				config_.Save(config_path_);
			if (Rml::Element* badge = Find(("updbadge-" + std::to_string(index)).c_str()))
				badge->SetProperty("display", "none");

			RefreshUpdateDetail();
		}
	}
	else if (StartsWith(id, "res-"))
	{
		if (draft_.custom_resolution)
			return; // presets are disabled while a custom resolution is active

		int width = 0;
		int height = 0;
		if (std::sscanf(id.c_str(), "res-%dx%d", &width, &height) == 2)
		{
			draft_.width = width;
			draft_.height = height;
			SyncInputsFromDraft();
			UpdateSettingsHighlights();
		}
	}
	else if (StartsWith(id, "dx-"))
	{
		draft_.dxlevel = std::atoi(id.c_str() + 3);
		UpdateSettingsHighlights();
	}
	else if (StartsWith(id, "lang-"))
	{
		draft_.language = id.substr(5);
		ui_lang_ = draft_.language; // live-preview the interface language
		ApplyLanguage();
		UpdateSettingsHighlights();
	}
	else if (id == "toggle-console")
	{
		draft_.console = !draft_.console;
		UpdateSettingsHighlights();
	}
	else if (id == "toggle-windowed")
	{
		draft_.windowed = !draft_.windowed;
		UpdateSettingsHighlights();
	}
	else if (id == "toggle-customres")
	{
		draft_.custom_resolution = !draft_.custom_resolution;
		if (!draft_.custom_resolution)
			HideCaret(); // the inputs are disabled; drop the caret overlay
		if (!draft_.custom_resolution)
		{
			// Switching presets back on: make sure a preset is selected.
			bool matched = false;
			for (const Resolution& resolution : kResolutions)
				matched = matched || IsResolution(draft_, resolution);
			if (!matched)
			{
				draft_.width = kDefaultResolution.width;
				draft_.height = kDefaultResolution.height;
			}
			SyncInputsFromDraft();
		}
		UpdateSettingsHighlights();
	}
	else if (id == "bg-photo")
	{
		draft_.background_mode = "photo";
		PreviewBackgroundFromDraft();
		UpdateSettingsHighlights();
	}
	else if (id == "bg-video")
	{
		draft_.background_mode = "video";
		PreviewBackgroundFromDraft();
		UpdateSettingsHighlights();
	}
	else if (id == "toggle-bg-sound")
	{
		draft_.background_sound = !draft_.background_sound;
		// Mute/unmute the live session instead of restarting the player.
		if (applied_bg_enable_ && !resolved_video_path_.empty())
		{
			video_player_.SetSoundEnabled(draft_.background_sound);
			applied_bg_sound_ = draft_.background_sound;
		}
		UpdateSettingsHighlights();
	}
}

// ---------------------------------------------------------------------------
// Tabs / status
// ---------------------------------------------------------------------------
void App::ShowTab(const std::string& tab)
{
	HideCaret();

	for (const char* name : { "home", "updates", "settings" })
	{
		const bool active = (tab == name);
		if (Rml::Element* element = Find((std::string("tab-") + name).c_str()))
			element->SetClass("active", active);
		if (Rml::Element* element = Find((std::string("page-") + name).c_str()))
			element->SetClass("active", active);
	}

	if (tab == "settings")
		EnterSettings();
	else if (tab == "updates")
		RefreshUpdates();
}

void App::RefreshStatus()
{
	const UiStrings& t = T();
	std::string text;
	switch (status_kind_)
	{
	case StatusKind::Preparing: text = t.status_preparing; break;
	case StatusKind::CheckLauncher: text = t.status_check_launcher; break;
	case StatusKind::CheckGame: text = t.status_check_game; break;
	case StatusKind::UpToDate: text = t.status_up_to_date; break;
	case StatusKind::UpdatesFailed: text = t.status_updates_failed; break;
	case StatusKind::Saved: text = t.status_saved; break;
	case StatusKind::Launching: text = t.status_launching; break;
	case StatusKind::GameRunning: text = t.status_game_running; break;
	case StatusKind::Downloading:
		text = std::string(t.status_downloading) + " " + status_detail_;
		break;
	case StatusKind::Custom: text = status_detail_; break;
	}

	SetText("status-text", text);
	if (Rml::Element* dot = Find("status-dot"))
	{
		dot->SetClass("ok", status_tone_ == "ok");
		dot->SetClass("warn", status_tone_ == "warn");
		dot->SetClass("busy", status_tone_ == "busy");
	}
}

void App::SetStatus(StatusKind kind, const std::string& detail, const std::string& tone)
{
	status_kind_ = kind;
	status_detail_ = detail;
	status_tone_ = tone;
	RefreshStatus();
}

void App::RefreshPlay()
{
	if (Rml::Element* play = Find("btn-play"))
		play->SetClass("disabled", play_state_ != PlayState::Ready);

	std::string text;
	switch (play_state_)
	{
	case PlayState::Ready: text = T().play; break;
	case PlayState::Launching: text = std::string(T().please_wait) + "!"; break;
	case PlayState::Disabled: text = T().please_wait; break;
	}
	SetText("play-text", text);
}

void App::SetPlayEnabled(bool enabled)
{
	play_state_ = enabled ? PlayState::Ready : PlayState::Disabled;
	RefreshPlay();
}

void App::SetBusy(bool busy)
{
	if (Rml::Element* spinner = Find("status-spinner"))
		spinner->SetClass("hidden", !busy);
	if (Rml::Element* dot = Find("status-dot"))
		dot->SetClass("hidden", busy);
}

void App::SetProgress(double fraction)
{
	if (Rml::Element* line = Find("progress-line"))
	{
		line->SetClass("hidden", false);
		line->SetClass("indeterminate", false);
	}
	if (Rml::Element* fill = Find("progress-fill"))
		fill->SetProperty("width", std::to_string(static_cast<int>(fraction * 100.0 + 0.5)) + "%");
}

void App::HideProgress()
{
	if (Rml::Element* line = Find("progress-line"))
		line->SetClass("hidden", true);
}

// Swaps the version label for the download read-out while a transfer runs. The
// status text keeps the animated phase line ("Updating Launcher... 25.4 MB").
void App::SetDownloadHud(bool on)
{
	for (const char* id : { "download-percent", "download-speed" })
	{
		if (Rml::Element* element = Find(id))
			element->SetClass("hidden", !on);
	}
	if (Rml::Element* element = Find("version-label"))
		element->SetClass("hidden", on);
}

void App::RefreshDownloadHud(int percent, double speed_mb)
{
	SetText("download-percent", std::to_string(percent) + "%");
	SetText("speed-value", FormatSize(static_cast<long long>(speed_mb * 1024.0)) + "/s");
}

// ---------------------------------------------------------------------------
// Animated phase line (bottom-left)
// ---------------------------------------------------------------------------
void App::ShowPhase(const std::string& base, const std::string& suffix)
{
	phase_anim_base_ = base;
	phase_anim_suffix_ = suffix;
	phase_anim_timer_ = 0.0;
	phase_anim_dots_ = 1;
	phase_anim_active_ = true;
	RefreshPhaseText();
}

void App::HidePhase()
{
	phase_anim_active_ = false;
}

void App::TickPhase(double delta_seconds)
{
	if (!phase_anim_active_)
		return;
	phase_anim_timer_ += delta_seconds;
	if (phase_anim_timer_ >= 0.35)
	{
		phase_anim_timer_ = 0.0;
		phase_anim_dots_ = (phase_anim_dots_ % 3) + 1; // . .. ... . ..
		RefreshPhaseText();
	}
}

void App::RefreshPhaseText()
{
	// The base and suffix only change when the phase does, so the animated part
	// is the dots alone. Everything before the dots is already on screen; the
	// text node is rewritten in place rather than rebuilding the markup.
	std::string dots;
	dots.append(static_cast<std::size_t>(phase_anim_dots_), '.');
	SetText("status-text", phase_anim_base_ + dots + phase_anim_suffix_);
}

// ---------------------------------------------------------------------------
// Custom smooth text caret
// ---------------------------------------------------------------------------
void App::ShowCaret(const std::string& input_id, int index)
{
	if (input_id != "input-width" && input_id != "input-height")
		return;
	const std::string value = ReadInput(input_id.c_str());
	caret_input_ = input_id;
	caret_element_ = (input_id == "input-width") ? "caret-width" : "caret-height";
	caret_index_ = index < 0 ? static_cast<int>(value.size()) : (std::min)(index, static_cast<int>(value.size()));
	caret_snap_ = true;
	if (Rml::Element* caret = Find(caret_element_.c_str()))
		caret->SetClass("on", true);
}

void App::HideCaret()
{
	caret_input_.clear();
	for (const char* id : { "caret-width", "caret-height" })
	{
		if (Rml::Element* element = Find(id))
			element->SetClass("on", false);
	}
}

void App::PlaceCaretFromMouse(const std::string& input_id, float mouse_x)
{
	Rml::Element* input = Find(input_id.c_str());
	if (!input)
		return;
	const Rml::String value = ReadInput(input_id.c_str());
	// The text starts at the input's border-box + border(1) + padding-left(12).
	const float text_left = input->GetAbsoluteLeft() + 13.0f;
	const float inside_x = mouse_x - text_left;

	int index = static_cast<int>(value.size());
	for (int i = 1; i <= static_cast<int>(value.size()); ++i)
	{
		const float width = static_cast<float>(
			Rml::ElementUtilities::GetStringWidth(input, value.substr(0, i).c_str()));
		if (width >= inside_x)
		{
			index = i - 1;
			break;
		}
	}
	ShowCaret(input_id, index);
}

void App::TickCaret(double delta_seconds)
{
	if (caret_input_.empty())
		return;
	Rml::Element* input = Find(caret_input_.c_str());
	Rml::Element* caret = caret_element_.empty() ? nullptr : Find(caret_element_.c_str());
	Rml::Element* container = Find("custom-inputs");
	if (!input || !caret || !container)
		return;

	const Rml::String value = ReadInput(caret_input_.c_str());
	const int len = static_cast<int>(value.size());
	caret_index_ = (std::max)(0, (std::min)(caret_index_, len));

	const float prefix_width = static_cast<float>(
		Rml::ElementUtilities::GetStringWidth(input, value.substr(0, caret_index_).c_str()));
	const float input_left = input->GetAbsoluteLeft() - container->GetAbsoluteLeft();
	// Border-box left + border(1) + padding-left(12), centred on the gap.
	caret_left_target_ = input_left + 13.0f + prefix_width - 1.0f;

	if (caret_snap_)
	{
		caret_left_current_ = caret_left_target_;
		caret_snap_ = false;
	}
	else
	{
		const float step = (float)(std::min)(1.0, delta_seconds * 18.0);
		caret_left_current_ += (caret_left_target_ - caret_left_current_) * step;
		if (std::fabs(caret_left_target_ - caret_left_current_) < 0.3f)
			caret_left_current_ = caret_left_target_;
	}

	caret->SetProperty("left", std::to_string(static_cast<int>(caret_left_current_ + 0.5f)) + "px");
}

void App::ShowTooltip(const std::string& text, const std::string& anchor_id)
{
	Rml::Element* tip = Find("social-tip");
	if (!tip)
		return;
	tip->SetInnerRML(EscapeMarkup(text));
	tip->SetProperty("left", anchor_id == "link-telegram" ? "52px" : "14px");
	tip->SetClass("show", true);
}

void App::HideTooltip()
{
	if (Rml::Element* tip = Find("social-tip"))
		tip->SetClass("show", false);
}

// ---------------------------------------------------------------------------
// Localization
// ---------------------------------------------------------------------------
void App::ApplyLanguage()
{
	const UiStrings& t = T();

	SetText("tab-home", t.tab_home);
	SetText("tab-updates", t.tab_updates);
	SetText("tab-settings", t.tab_settings);

	SetText("home-tagline", t.home_tagline);
	SetText("chip-key-appid", t.chip_appid);
	SetText("chip-key-resolution", t.chip_resolution);
	SetText("chip-key-client", t.chip_client);

	SetText("updates-title", t.updates_title);
	SetText("updates-sub", t.updates_sub);
	SetText("settings-title", t.settings_title);
	SetText("settings-sub", t.settings_sub);
	SetText("btn-save", t.save);

	SetText("card-title-display", t.card_display);
	SetText("card-title-graphics", t.card_graphics);
	SetText("card-title-game", t.card_game);
	SetText("card-title-advanced", t.card_advanced);

	SetText("label-presets", t.label_presets);
	SetText("label-customres", t.label_custom_res);
	SetText("label-dx", t.label_dx);
	SetText("label-language", t.label_language);
	SetText("label-install", t.label_install);
	SetText("btn-browse-gdir", t.setup_browse);
	SetText("label-extra", t.label_extra);

	SetText("label-console", t.toggle_console);
	SetText("label-windowed", t.toggle_windowed);
	SetText("unit-pixels", t.unit_pixels);

	SetText("card-title-background", t.card_background);
	SetText("label-bg-sound", t.label_bg_sound);
	UpdateBackgroundControls();

	RefreshStatus();
	RefreshPlay();
	RefreshHome();
	RefreshVersionLabel();
	RefreshUpdates();
}

// ---------------------------------------------------------------------------
// Home / version
// ---------------------------------------------------------------------------
void App::RefreshHome()
{
	if (Rml::Element* element = Find("home-resolution"))
		element->SetInnerRML(std::to_string(config_.width) + " &#215; " + std::to_string(config_.height));
	SetText("home-game-version", config_.game_version);
}

void App::RefreshVersionLabel()
{
	SetText("version-label", std::string(T().version_prefix) + " " + config_.launcher_version);
}

// ---------------------------------------------------------------------------
// Update availability
// ---------------------------------------------------------------------------
void App::RefreshAvailability()
{
	const UpdateEntry* launcher = database_.Latest(true);
	const UpdateEntry* game = database_.Latest(false);
	// Only an entry that actually carries a manifest can be installed; a newer
	// entry without one is advertised but skipped by the updater.
	launcher_update_available_ = launcher && CompareVersions(launcher->version, config_.launcher_version) > 0;
	game_update_available_ = game && !game->manifest.empty() && CompareVersions(game->version, config_.game_version) > 0;
}

const std::string& App::InstalledVersion(const UpdateEntry& entry) const
{
	return entry.launcher ? config_.launcher_version : config_.game_version;
}

bool App::IsAvailable(const UpdateEntry& entry) const
{
	return CompareVersions(entry.version, InstalledVersion(entry)) > 0;
}

std::vector<std::string> App::NotesFor(const UpdateEntry& entry) const
{
	// What was typed at publish time is what the release should say, so the
	// catalogue's text wins whenever it is present. The notes compiled into
	// this build are the safety net for versions the catalogue carries no
	// text for - without that fallback a release could ship with no words at
	// all, and the compiled copy is guaranteed to exist offline.
	if (!entry.changes.empty())
		return entry.changes;

	if (!entry.launcher)
		return entry.changes;

	return LauncherNotesFor(entry.version);
}

std::string App::SeenKey(const UpdateEntry& entry) const
{
	return (entry.launcher ? "L:" : "G:") + entry.version;
}

bool App::HasNew(const UpdateEntry& entry) const
{
	// "NEW" means the release has not been opened yet, not that it is still
	// pending. Updates install themselves at launch, so by the time the tab is
	// read everything is already on disk; gating on IsAvailable() made every
	// badge vanish before it could ever be seen.
	const std::string key = SeenKey(entry);
	return std::find(config_.seen_updates.begin(), config_.seen_updates.end(), key) == config_.seen_updates.end();
}

std::size_t App::LatestIndex(bool launcher) const
{
	const std::vector<UpdateEntry>& entries = database_.Entries();
	std::size_t best = entries.size();
	for (std::size_t i = 0; i < entries.size(); ++i)
	{
		if (entries[i].launcher != launcher)
			continue;
		if (best == entries.size() || CompareVersions(entries[i].version, entries[best].version) > 0)
			best = i;
	}
	return best;
}

// ---------------------------------------------------------------------------
// Boot-time check
// ---------------------------------------------------------------------------
void App::BeginCheck()
{
	phase_ = Phase::CheckingLauncher;
	phase_timer_ = 0.0;

	SetPlayEnabled(false);
	SetBusy(true);
	SetDownloadHud(false);
	// The bottom progress line is reserved for real transfers. The boot check
	// reports through the spinner and the "Checking..." status text, so the
	// bar must not sweep across the window on every launch (it reads as a
	// stray line crawling over the video background).
	if (Rml::Element* line = Find("progress-line"))
		line->SetClass("indeterminate", false);
	HideProgress();
	SetStatus(StatusKind::CheckLauncher);
	ShowPhase(T().status_check_launcher, "");

	catalogue_consumed_ = false;
	speed_last_bytes_ = 0;
	speed_bps_ = 0.0;
	speed_timer_ = 0.0;

	if (config_.update_base_url.empty())
	{
		// No update server configured: the bundled catalogue is all we have.
		updater_active_ = false;
		return;
	}

	// Launcher first: if the launcher itself needs updating, that happens before
	// the game pass, so the freshly updated launcher is the one that goes on to
	// install the game files.
	StartLauncherPass();
}

void App::TickCheck(double delta_seconds)
{
	// No server configured (or a check that already wrapped up): a short
	// cosmetic pass so the boot sequence still reads naturally, then done.
	if (!updater_active_)
	{
		phase_timer_ += delta_seconds;
		if (phase_ == Phase::CheckingLauncher)
		{
			if (phase_timer_ < 0.6)
				return;
			phase_ = Phase::CheckingGame;
			phase_timer_ = 0.0;
			SetStatus(StatusKind::CheckGame);
			ShowPhase(T().status_check_game, "");
			return;
		}
		if (phase_timer_ < 0.6)
			return;
		FinishBoot();
		return;
	}

	const UpdateProgress progress = updater_.Snapshot();

	// Show the served catalogue as soon as it arrives; any transfer keeps
	// running in the background while the Updates tab is already populated.
	if (progress.catalogue_ready && !catalogue_consumed_)
	{
		catalogue_consumed_ = true;
		ApplyRemoteCatalogue(progress.catalogue_json);
	}

	switch (progress.stage)
	{
	case UpdateStage::Idle:
		break;
	case UpdateStage::Fetching:
		SetPhase(Phase::CheckingLauncher, StatusKind::CheckLauncher, T().status_check_launcher);
		break;
	case UpdateStage::Analyzing:
		if (boot_pass_ == BootPass::Launcher)
			SetPhase(Phase::CheckingLauncher, StatusKind::CheckLauncher, T().status_check_launcher);
		else
			SetPhase(Phase::CheckingGame, StatusKind::CheckGame, T().status_check_game);
		break;
	case UpdateStage::Downloading:
	case UpdateStage::Finalizing:
		if (phase_ != Phase::Downloading)
			BeginRemoteDownload(progress);
		else
			TickRemoteDownload(progress, delta_seconds);
		break;
	case UpdateStage::Complete:
		updater_active_ = false;
		if (boot_pass_ == BootPass::Launcher)
			FinishLauncherPass(progress);
		else
			FinishRemoteDownload(progress);
		break;
	case UpdateStage::Failed:
		updater_active_ = false;
		if (boot_pass_ == BootPass::Launcher)
		{
			// A launcher check that cannot complete must never block the game.
			StartGamePass();
			break;
		}
		FinishBoot();
		// A transfer that failed after the catalogue loaded is worth flagging;
		// an unreachable server simply leaves the bundled list in place.
		if (!progress.offline)
			SetStatus(StatusKind::UpdatesFailed, std::string(), "warn");
		break;
	case UpdateStage::Cancelled:
		updater_active_ = false;
		if (boot_pass_ == BootPass::Launcher)
			StartGamePass();
		else
			FinishBoot();
		break;
	}
}

// ---------------------------------------------------------------------------
// Real download (driven by the background Updater)
// ---------------------------------------------------------------------------
void App::SetPhase(Phase phase, StatusKind status, const std::string& phase_line)
{
	if (phase_ == phase)
		return;
	phase_ = phase;
	phase_timer_ = 0.0;
	SetStatus(status);
	ShowPhase(phase_line, "");
}

void App::ApplyRemoteCatalogue(const std::string& json)
{
	if (!database_.LoadFromJson(json))
		return;

	// Cache the served list so the Updates tab still works offline next time.
	database_.Save(database_path_);
	order_ = database_.OrderNewestFirst();
	RefreshAvailability();
	RebuildGroups();
	RefreshUpdates();
}

void App::BeginRemoteDownload(const UpdateProgress& progress)
{
	phase_ = Phase::Downloading;
	phase_timer_ = 0.0;
	speed_last_bytes_ = progress.bytes_done;
	speed_bps_ = 0.0;
	speed_timer_ = 0.0;

	SetBusy(true);
	SetDownloadHud(true);
	SetProgress(0.0);
	const bool launcher_pass = boot_pass_ == BootPass::Launcher;
	SetStatus(StatusKind::Downloading, progress.version.empty() ? T().detail_game : progress.version);
	ShowPhase(launcher_pass ? T().phase_updating_launcher : T().phase_updating_game,
		" (" + FormatBytes(progress.bytes_done) + " / " + FormatBytes(progress.bytes_total) + ")");
}

void App::TickRemoteDownload(const UpdateProgress& progress, double delta_seconds)
{
	const double fraction = progress.bytes_total > 0
		? (std::min)(1.0, static_cast<double>(progress.bytes_done) / static_cast<double>(progress.bytes_total))
		: 0.0;
	SetProgress(fraction);

	// Speed, smoothed over a short window so the read-out is not jittery.
	speed_timer_ += delta_seconds;
	if (speed_timer_ >= 0.5)
	{
		const double instant = static_cast<double>(progress.bytes_done - speed_last_bytes_) / speed_timer_;
		speed_bps_ = speed_bps_ > 0.0 ? (speed_bps_ * 0.4 + instant * 0.6) : instant;
		speed_last_bytes_ = progress.bytes_done;
		speed_timer_ = 0.0;
	}

	const int percent = static_cast<int>(fraction * 100.0 + 0.5);
	RefreshDownloadHud(percent, speed_bps_ / (1024.0 * 1024.0));

	// The animated phase line doubles as the byte read-out during a transfer.
	phase_anim_suffix_ = " (" + FormatBytes(progress.bytes_done) + " / " + FormatBytes(progress.bytes_total) + ")";
	RefreshPhaseText();
}

void App::FinishRemoteDownload(const UpdateProgress& progress)
{
	// A run only "counts" when every file transferred. If a few were skipped
	// (flaky host, or a file absent on the server) the old version is kept so
	// the next launch targets the same version again and retries just those
	// files; the completed ones are trusted via the state cache and skipped.
	const bool complete = progress.files_failed == 0;

	if (!progress.version.empty() && complete)
	{
		config_.game_version = progress.version;
		config_.Save(config_path_);
	}

	FinishBoot();

	if (!progress.version.empty() && !complete)
	{
		SetStatus(StatusKind::Custom,
			"Update incomplete - " + std::to_string(progress.files_failed) +
				" file(s) will retry on next launch",
			"warn");
	}
}

// ---------------------------------------------------------------------------
// Launcher self-update
// ---------------------------------------------------------------------------
void App::StartLauncherPass()
{
	boot_pass_ = BootPass::Launcher;
	updater_active_ = true;
	EnsureDirectory(stage_dir_);
	updater_.Start(config_.update_base_url, stage_dir_, stage_state_path_,
		config_.launcher_version, UpdateKind::Launcher);
}

void App::StartGamePass()
{
	boot_pass_ = BootPass::Game;
	catalogue_consumed_ = false; // the second pass fetches the catalogue again
	updater_active_ = true;
	updater_.Start(config_.update_base_url, config_.game_dir,
		JoinPath(data_dir_, "update_state.json"), config_.game_version, UpdateKind::Game);
}

void App::FinishLauncherPass(const UpdateProgress& progress)
{
	const bool newer = !progress.version.empty() &&
		CompareVersions(progress.version, config_.launcher_version) > 0;

	if (newer && progress.files_failed == 0)
	{
		// Everything is staged and verified: hand the swap to a script and quit
		// so the locked SELauncher.exe and FFmpeg DLLs can be replaced.
		ApplyLauncherUpdate(progress.version);
		return;
	}

	StartGamePass();
}

void App::ApplyLauncherUpdate(const std::string& version)
{
	const std::string install_dir = ExeDirectory();
	const std::string script = JoinPath(stage_dir_, "apply_update.bat");

	// The running SELauncher.exe - and any FFmpeg DLL the video backdrop has
	// loaded - cannot be replaced while this process lives. So the staged bundle
	// is handed to a tiny script that waits for our pid to disappear, copies the
	// files over the install, drops a marker naming the new version and starts
	// the launcher again. The next run adopts that version (ReconcileLauncherSwap).
	std::string bat;
	bat += "@echo off\r\n";
	bat += "setlocal\r\n";
	bat += "set \"PID=%~1\"\r\n";
	bat += "set \"VER=%~2\"\r\n";
	bat += "set /a tries=0\r\n";
	bat += ":wait\r\n";
	bat += "tasklist /FI \"PID eq %PID%\" 2>nul | find \"%PID%\" >nul\r\n";
	bat += "if errorlevel 1 goto apply\r\n";
	bat += "set /a tries+=1\r\n";
	bat += "if %tries% GEQ 300 goto apply\r\n";
	bat += "ping -n 2 127.0.0.1 >nul\r\n";
	bat += "goto wait\r\n";
	bat += ":apply\r\n";
	bat += "if not exist \"" + stage_dir_ + "\\SELauncher\\\" goto exe\r\n";
	bat += "robocopy \"" + stage_dir_ + "\\SELauncher\" \"" + install_dir +
		"\\SELauncher\" /E /R:3 /W:1 /NFL /NDL /NJH /NJS >nul\r\n";
	bat += "if errorlevel 8 goto end\r\n";
	bat += ":exe\r\n";
	bat += "if not exist \"" + stage_dir_ + "\\SELauncher.exe\" goto ok\r\n";
	bat += "copy /Y \"" + stage_dir_ + "\\SELauncher.exe\" \"" + install_dir + "\\SELauncher.exe\" >nul\r\n";
	bat += "if errorlevel 1 goto end\r\n";
	bat += ":ok\r\n";
	bat += ">\"" + stage_dir_ + "\\.swap_ok\" echo %VER%\r\n";
	bat += "start \"\" \"" + install_dir + "\\SELauncher.exe\"\r\n";
	bat += ":end\r\n";

	if (!WriteTextFile(script, bat))
	{
		StartGamePass();
		return;
	}

	const std::wstring command = L"cmd.exe /c \"" + ToWide(script) + L"\" " +
		std::to_wstring(GetCurrentProcessId()) + L" " + ToWide(version);
	const std::wstring work_dir = ToWide(stage_dir_);

	STARTUPINFOW startup = {};
	startup.cb = sizeof(startup);
	startup.dwFlags = STARTF_USESHOWWINDOW;
	startup.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION info = {};
	if (!CreateProcessW(nullptr, const_cast<wchar_t*>(command.c_str()), nullptr, nullptr, FALSE,
			CREATE_NO_WINDOW, nullptr, work_dir.c_str(), &startup, &info))
	{
		StartGamePass();
		return;
	}
	CloseHandle(info.hProcess);
	CloseHandle(info.hThread);

	// Quit so the script can take the locks and finish the swap.
	phase_ = Phase::Idle;
	PostMessageW(window_, WM_CLOSE, 0, 0);
}

void App::ReconcileLauncherSwap(const std::string& marker_path)
{
	std::string text;
	if (!ReadTextFile(marker_path, text))
		return;

	// The marker is written by the swap script's "echo", so trim the line ending.
	while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' '))
		text.pop_back();

	if (!text.empty() && CompareVersions(text, config_.launcher_version) > 0)
	{
		config_.launcher_version = text;
		config_.Save(config_path_);
	}

	DeleteFileW(ToWide(marker_path).c_str());
}

void App::FinishBoot()
{
	phase_ = Phase::Idle;
	phase_timer_ = 0.0;

	RefreshAvailability();
	RefreshHome();
	RefreshVersionLabel();
	RefreshUpdates();

	SetBusy(false);
	SetDownloadHud(false);
	HideProgress();
	HidePhase(); // replaced by the final static status

	// A failed transfer never withholds Play: whatever files are present stay
	// usable and the download is retried on the next launch.
	SetPlayEnabled(true);
	// Keep the one-time "background video unavailable" note visible: the boot
	// check finishing must not overwrite it with the generic up-to-date line.
	if (video_failure_reported_)
		SetStatus(StatusKind::Custom, T().status_video_failed, "warn");
	else
		SetStatus(StatusKind::UpToDate, std::string(), "ok");
}

// ---------------------------------------------------------------------------
// Updates tab
// ---------------------------------------------------------------------------
void App::RebuildGroups()
{
	groups_.clear();
	for (const std::size_t index : order_)
	{
		const UpdateEntry& entry = database_.Entries()[index];
		if (groups_.empty() || groups_.back().date != entry.date)
		{
			DateGroup group;
			group.date = entry.date;
			groups_.push_back(group);
		}
		groups_.back().entries.push_back(index);
	}
}

void App::RefreshUpdates()
{
	order_ = database_.OrderNewestFirst();
	RebuildGroups();
	if (groups_.empty())
		selected_ = 0;
	else if (selected_ >= groups_.size())
		selected_ = groups_.size() - 1;

	std::string list;
	for (std::size_t i = 0; i < groups_.size(); ++i)
	{
		const DateGroup& group = groups_[i];
		bool has_new = false;
		for (const std::size_t index : group.entries)
			has_new = has_new || HasNew(database_.Entries()[index]);

		list += "<div class=\"update-row";
		if (i == selected_)
			list += " sel";
		list += "\" id=\"upd-" + std::to_string(i) + "\">";
		list += "<div class=\"update-row-date\">" + EscapeMarkup(group.date) + "</div>";
		if (has_new)
			list += "<div class=\"update-badge\" id=\"updbadge-" + std::to_string(i) + "\">" + EscapeMarkup(T().badge_new) + "</div>";
		list += "</div>";
	}

	if (Rml::Element* element = Find("update-list"))
		element->SetInnerRML(list);

	RefreshUpdateDetail();
}

void App::RefreshUpdateDetail()
{
	Rml::Element* detail = Find("update-detail");
	if (!detail)
		return;

	if (groups_.empty() || selected_ >= groups_.size())
	{
		detail->SetInnerRML("<div class=\"detail-empty\">" + EscapeMarkup(T().detail_empty) + "</div>");
		return;
	}

	const DateGroup& group = groups_[selected_];

	std::string html;
	html += "<div class=\"detail-date\">" + EscapeMarkup(group.date) + "</div>";

	// One block per release, not one per kind: a date can carry several
	// launcher builds (or several game builds) when two updates land on the
	// same day, and folding them into a single block stacked two version
	// titles into one message. Launcher releases read first, then game files,
	// matching the coloured sections.
	for (int pass = 0; pass < 2; ++pass)
	{
		const bool want_launcher = (pass == 0);

		for (const std::size_t index : group.entries)
		{
			const UpdateEntry& entry = database_.Entries()[index];
			if (entry.launcher != want_launcher)
				continue;

			const char* kind_class = want_launcher ? "launcher" : "game";
			const char* title = want_launcher ? T().detail_launcher : T().detail_game;

			const bool installed = !IsAvailable(entry);
			const std::vector<std::string> changes = installed ? NotesFor(entry) : std::vector<std::string>();

			html += "<div class=\"detail-section ";
			html += kind_class;
			html += "\">";

			html += "<div class=\"detail-section-title ";
			html += kind_class;
			html += "\">" + EscapeMarkup(title);
			if (!entry.version.empty())
				html += " " + EscapeMarkup(entry.version);
			// Never an action: an entry is either already on disk, or this
			// launch is pulling it in by itself. When the server advertises a
			// version without a payload there is nothing to say at all.
			const char* state = installed
				? T().detail_installed
				: (!entry.manifest.empty() ? T().detail_installing : nullptr);
			if (state)
			{
				html += " <span class=\"detail-state\">";
				html += EscapeMarkup(state);
				html += "</span>";
			}
			html += "</div>";

			// An update describes itself only once it is on disk. Before that
			// the entry is listed as available and the notes stay hidden.
			if (changes.empty())
			{
				html += "</div>";
				continue;
			}

			html += "<div class=\"detail-changes\">";
			for (const std::string& change : changes)
			{
				html += "<div class=\"detail-change\"><span class=\"bullet\"></span><span class=\"detail-change-text\">";
				html += EscapeMarkup(change);
				html += "</span></div>";
			}
			html += "</div>";

			html += "</div>";
		}
	}

	detail->SetInnerRML(html);
}

// ---------------------------------------------------------------------------
// Settings tab
// ---------------------------------------------------------------------------
void App::EnterSettings()
{
	draft_ = config_;
	ui_lang_ = config_.language;
	SyncInputsFromDraft();
	ApplyLanguage();
	BuildSettingsSegments();
	UpdateSettingsHighlights();
	SetText("settings-game-dir", config_.game_dir);
}

void App::ApplyCustomResolutionState()
{
	const bool custom = draft_.custom_resolution;

	for (const char* id : { "input-width", "input-height" })
	{
		Rml::Element* element = Find(id);
		if (!element)
			continue;
		if (Rml::ElementFormControl* control = dynamic_cast<Rml::ElementFormControl*>(element))
			control->SetDisabled(!custom);
		element->SetClass("disabled", !custom);
	}
	if (Rml::Element* row = Find("custom-inputs"))
		row->SetClass("disabled", !custom);
}

void App::UpdateSettingsHighlights()
{
	for (const Resolution& resolution : kResolutions)
	{
		const std::string id = "res-" + std::to_string(resolution.width) + "x" + std::to_string(resolution.height);
		if (Rml::Element* element = Find(id.c_str()))
		{
			element->SetClass("sel", !draft_.custom_resolution && IsResolution(draft_, resolution));
			element->SetClass("disabled", draft_.custom_resolution);
		}
	}

	for (const int level : kDxLevels)
	{
		const std::string id = "dx-" + std::to_string(level);
		if (Rml::Element* element = Find(id.c_str()))
			element->SetClass("sel", draft_.dxlevel == level);
	}

	for (int i = 0; i < kLanguageCount; ++i)
	{
		const std::string id = "lang-" + std::string(kLanguageCodes[i]);
		if (Rml::Element* element = Find(id.c_str()))
			element->SetClass("sel", draft_.language == kLanguageCodes[i]);
	}

	if (Rml::Element* element = Find("toggle-console"))
		element->SetClass("on", draft_.console);
	if (Rml::Element* element = Find("toggle-windowed"))
		element->SetClass("on", draft_.windowed);
	if (Rml::Element* element = Find("toggle-customres"))
		element->SetClass("on", draft_.custom_resolution);

	if (Rml::Element* element = Find("bg-photo"))
		element->SetClass("sel", draft_.background_mode == "photo");
	if (Rml::Element* element = Find("bg-video"))
		element->SetClass("sel", draft_.background_mode == "video");
	if (Rml::Element* element = Find("toggle-bg-sound"))
		element->SetClass("on", draft_.background_sound);

	UpdateBackgroundControls();

	ApplyCustomResolutionState();
}

void App::UpdateBackgroundControls()
{
	const bool video = draft_.background_mode == "video";

	// The file row shows the fixed photo/video clip. The path is informational
	// only: users pick the mode, not the files.
	SetText("label-bg-file", video ? T().bg_video : T().bg_photo);
	SetText("bg-file-path", video ? draft_.background_video : std::string("ui/banner.png"));

	// The sound toggle only exists for the video background.
	if (Rml::Element* toggle = Find("toggle-bg-sound"))
		toggle->SetClass("hidden", !video);
}

void App::OnSaveSettings()
{
	SyncSettingsInputs();
	config_ = draft_;
	config_.Save(config_path_);

	ui_lang_ = config_.language;
	SyncInputsFromDraft();
	ApplyLanguage();
	BuildSettingsSegments();
	UpdateSettingsHighlights();
	ApplyBackgroundFromConfig();
	SetStatus(StatusKind::Saved, std::string(), "ok");
}

void App::OnFabricateUpdate()
{
	const bool launcher = (database_.Entries().size() % 2) == 0;
	const std::size_t index = database_.Fabricate(launcher);
	database_.Save(database_path_);

	order_ = database_.OrderNewestFirst();
	RebuildGroups();
	for (std::size_t i = 0; i < groups_.size(); ++i)
	{
		const std::vector<std::size_t>& entries = groups_[i].entries;
		if (std::find(entries.begin(), entries.end(), index) != entries.end())
		{
			selected_ = i;
			break;
		}
	}

	RefreshAvailability();
	RefreshUpdates();

	// Re-run the automatic flow so the fabricated update is detected and
	// installed just like a real one.
	BeginCheck();
}

// ---------------------------------------------------------------------------
// Launch sequence
// ---------------------------------------------------------------------------
void App::OnPlay()
{
	if (game_.IsRunning())
		return;

	phase_ = Phase::Launching;
	phase_timer_ = 0.0;
	launch_duration_ = 1.8;

	play_state_ = PlayState::Launching;
	RefreshPlay();
	SetBusy(true);
	SetProgress(0.0);
	SetStatus(StatusKind::Launching);
}

void App::TickLaunch(double delta_seconds)
{
	phase_timer_ += delta_seconds;
	const double progress = launch_duration_ > 0.0 ? (std::min)(1.0, phase_timer_ / launch_duration_) : 1.0;
	SetProgress(progress);

	if (progress < 1.0)
		return;

	// The wait is over: start the game, then close the launcher.
	std::string error;
	if (game_.Start(config_, error))
	{
		game_running_ = true;
		phase_ = Phase::Idle;
		PostMessageW(window_, WM_CLOSE, 0, 0);
	}
	else
	{
		phase_ = Phase::Idle;
		phase_timer_ = 0.0;
		SetBusy(false);
		HideProgress();
		SetPlayEnabled(true);
		SetStatus(StatusKind::Custom, error, "warn");
	}
}

void App::PollGame()
{
	if (!game_.IsRunning())
		return;
	if (game_.PollRunning())
		return;

	game_running_ = false;
	SetStatus(StatusKind::UpToDate, std::string(), "ok");
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
Rml::Element* App::Find(const char* id) const
{
	return document_ ? document_->GetElementById(id) : nullptr;
}

void App::SetText(const char* id, const std::string& text)
{
	Rml::Element* element = Find(id);
	if (!element)
		return;

	// SetInnerRML reparses the string as markup and dirties layout, which is far
	// more work than this needs: the status/phase line is rebuilt every ~0.35s
	// while a check or download runs, and that churn shows up as the backdrop
	// stuttering. Escaping the text and assigning it as the element's value
	// skips the markup pass entirely. Callers that genuinely pass markup use
	// SetInnerRML directly.
	const Rml::String escaped = EscapeMarkup(text);
	if (Rml::ElementText* text_element = dynamic_cast<Rml::ElementText*>(element->GetFirstChild()))
		text_element->SetText(escaped);
	else
		element->SetInnerRML(escaped);
}

std::string App::ReadInput(const char* id) const
{
	Rml::Element* element = Find(id);
	if (!element)
		return std::string();
	if (Rml::ElementFormControl* control = dynamic_cast<Rml::ElementFormControl*>(element))
		return control->GetValue();
	return element->GetAttribute<Rml::String>("value", "");
}

void App::WriteInput(const char* id, const std::string& value)
{
	Rml::Element* element = Find(id);
	if (!element)
		return;
	if (Rml::ElementFormControl* control = dynamic_cast<Rml::ElementFormControl*>(element))
		control->SetValue(value);
	else
		element->SetAttribute("value", value);
}

void App::SyncInputsFromDraft()
{
	WriteInput("input-width", std::to_string(draft_.width));
	WriteInput("input-height", std::to_string(draft_.height));
	WriteInput("input-extra", draft_.extra_args);
}

void App::SyncSettingsInputs()
{
	const int width = std::atoi(ReadInput("input-width").c_str());
	const int height = std::atoi(ReadInput("input-height").c_str());
	if (width >= 320)
		draft_.width = width;
	if (height >= 200)
		draft_.height = height;
	draft_.extra_args = ReadInput("input-extra");
}

void App::BuildSettingsSegments()
{
	std::string resolution;
	for (const Resolution& preset : kResolutions)
	{
		const std::string id = "res-" + std::to_string(preset.width) + "x" + std::to_string(preset.height);
		resolution += "<div class=\"seg-item\" id=\"" + id + "\">" + std::to_string(preset.width) + " &#215; " + std::to_string(preset.height) + "</div>";
	}
	if (Rml::Element* element = Find("seg-resolution"))
		element->SetInnerRML(resolution);

	std::string dx;
	for (const int level : kDxLevels)
		dx += "<div class=\"seg-item\" id=\"dx-" + std::to_string(level) + "\">" + std::to_string(level) + "</div>";
	if (Rml::Element* element = Find("seg-dx"))
		element->SetInnerRML(dx);

	std::string language;
	for (int i = 0; i < kLanguageCount; ++i)
		language += "<div class=\"seg-item\" id=\"lang-" + std::string(kLanguageCodes[i]) + "\">" + std::string(kLanguageLabels[i]) + "</div>";
	if (Rml::Element* element = Find("seg-lang"))
		element->SetInnerRML(language);

	std::string background;
	background += "<div class=\"seg-item\" id=\"bg-photo\">" + std::string(T().bg_photo) + "</div>";
	background += "<div class=\"seg-item\" id=\"bg-video\">" + std::string(T().bg_video) + "</div>";
	if (Rml::Element* element = Find("seg-background"))
		element->SetInnerRML(background);
}

// ---------------------------------------------------------------------------
// Background video
// ---------------------------------------------------------------------------
std::string App::ResolveVideoPath(const std::string& path) const
{
	if (path.empty())
		return std::string();
	std::string normalized = path;
	std::replace(normalized.begin(), normalized.end(), '\\', '/');
	if (normalized == "ui/background.mp4")
	{
		std::string extracted;
		return ExtractAssetToTemp("ui/background.mp4", extracted) ? extracted : std::string();
	}

	// Drive-letter or UNC paths are used as-is; everything else lives in the
	// launcher's own SELauncher folder (next to the exe, or the game folder).
	if (path.size() >= 2 && path[1] == ':')
		return path;
	if (path.size() >= 2 && path[0] == '\\' && path[1] == '\\')
		return path;
	return JoinPath(data_dir_, path);
}

void App::SetVideoClass(bool on)
{
	if (Rml::Element* app = Find("app"))
		app->SetClass("video-bg", on);
}

void App::SetVideoLoadingClass(bool on)
{
	if (on == video_loading_)
		return;
	video_loading_ = on;
	if (Rml::Element* app = Find("app"))
		app->SetClass("video-loading", on);
}

void App::SetVideoBackground(bool enable, const std::string& path, bool sound)
{
	// No-op when the requested background is already applied.
	if (enable == applied_bg_enable_ && path == applied_bg_path_ && sound == applied_bg_sound_)
		return;

	video_player_.Stop();
	if (resolved_video_embedded_ && !resolved_video_path_.empty())
		DeleteFileW(ToWide(resolved_video_path_).c_str());
	if (render_)
		render_->ClearBackdrop();
	SetVideoClass(false);
	// Drop the loading state too: otherwise leaving video mode while the first
	// frame is still pending would leave the flag set behind the photo banner.
	SetVideoLoadingClass(false);
	resolved_video_path_.clear();
	resolved_video_embedded_ = false;
	video_active_ = false;
	video_frame_shown_ = false;
	video_first_frame_deadline_ = 0.0;
	video_failure_reported_ = false;

	applied_bg_enable_ = enable;
	applied_bg_path_ = path;
	applied_bg_sound_ = sound;

	if (!enable)
		return;

	const std::string resolved = ResolveVideoPath(path);
	if (resolved.empty() || !FileExists(resolved))
	{
		// Missing/unreadable clip: silent fallback to the photo banner with
		// a one-time status note.
		video_failure_reported_ = true;
		SetStatus(StatusKind::Custom, T().status_video_failed, "warn");
		return;
	}

	resolved_video_path_ = resolved;
	std::string normalized_path = path;
	std::replace(normalized_path.begin(), normalized_path.end(), '\\', '/');
	resolved_video_embedded_ = normalized_path == "ui/background.mp4";
	video_player_.Start(resolved, sound);

	// Hold the UI out of the way until the clip's first frame is on screen: the
	// launcher shell is opaque and would otherwise sit over the backdrop while
	// the file opens, so the video would only appear seconds later. The deadline
	// keeps that from becoming permanent if no frame ever arrives.
	LARGE_INTEGER freq;
	LARGE_INTEGER now;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&now);
	video_first_frame_deadline_ = static_cast<double>(now.QuadPart) / static_cast<double>(freq.QuadPart) +
		kFirstFrameTimeoutSeconds;
	SetVideoLoadingClass(true);
}

void App::ApplyBackgroundFromConfig()
{
	SetVideoBackground(config_.background_mode == "video", config_.background_video, config_.background_sound);
}

void App::PreviewBackgroundFromDraft()
{
	SetVideoBackground(draft_.background_mode == "video", draft_.background_video, draft_.background_sound);
}

void App::FailVideo(const std::string& message)
{
	video_player_.Stop();
	if (resolved_video_embedded_ && !resolved_video_path_.empty())
		DeleteFileW(ToWide(resolved_video_path_).c_str());
	if (render_)
		render_->ClearBackdrop();
	SetVideoClass(false);
	SetVideoLoadingClass(false); // always put the launcher UI back on screen
	resolved_video_path_.clear();
	resolved_video_embedded_ = false;
	video_active_ = false;
	video_frame_shown_ = false;
	video_first_frame_deadline_ = 0.0;
	video_failure_reported_ = true;
	applied_bg_enable_ = false; // so the next settings change re-applies the background
	SetStatus(StatusKind::Custom, message, "warn");
}

void App::TickVideo(double /*delta_seconds*/)
{
	if (!render_)
		return;
	const VideoPlayer::State state = video_player_.GetState();

	if (state == VideoPlayer::State::Failed)
	{
		// Bad file, missing FFmpeg DLLs, or the clip died mid-play: keep the photo
		// background and say so. Reporting a background that stopped playing is
		// more useful than failing silently. Not retried until a setting changes.
		FailVideo(T().status_video_failed);
		return;
	}

	if (state == VideoPlayer::State::Playing && !video_active_)
	{
		video_active_ = true;
		SetVideoClass(true);
	}

	// The launcher UI is hidden from Start() until the first frame lands, so the
	// deadline is checked before the Playing gate: a clip that opens cleanly but
	// never yields a picture (audio-only, damaged stream, decoder spin) must not
	// leave a blank window, and neither must a worker that stalls before it ever
	// reports Playing. Both cases land on the same failure path.
	if (!video_frame_shown_ && video_first_frame_deadline_ > 0.0)
	{
		LARGE_INTEGER freq;
		LARGE_INTEGER now;
		QueryPerformanceFrequency(&freq);
		QueryPerformanceCounter(&now);
		const double seconds = static_cast<double>(now.QuadPart) / static_cast<double>(freq.QuadPart);
		if (seconds >= video_first_frame_deadline_)
		{
			FailVideo(T().status_video_failed);
			return;
		}
	}

	if (!video_active_)
		return;

	const double clock = video_player_.GetClock();
	if (video_player_.PollFrame(clock, video_staging_.data()))
	{
		render_->SetBackdrop(video_staging_.data());
		if (!video_frame_shown_)
		{
			video_frame_shown_ = true;
			video_first_frame_deadline_ = 0.0;
			SetVideoLoadingClass(false);
		}
	}
}

} // namespace se
