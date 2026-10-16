/*
 * Localization.h
 *
 * The launcher UI is available in the same four languages the game ships
 * with. A language is chosen by its engine code (as passed to -language) and
 * maps to a table of translated interface strings.
 */
#pragma once

#include <string>

namespace se {

// Engine language codes, in the order they appear in Settings.
constexpr const char* kLanguageCodes[] = { "english", "schinese", "portuguese", "russian" };
constexpr const char* kLanguageLabels[] = { "English", "简体中文", "Português", "Русский" };
constexpr int kLanguageCount = 4;

// Maps any stored code to a valid index (unknown codes fall back to English).
int LanguageIndex(const std::string& code);

// Every user-visible string the launcher owns. Dynamic lines are composed from
// the pieces below so each language can order words naturally.
struct UiStrings {
	const char* tab_home;
	const char* tab_updates;
	const char* tab_settings;

	const char* home_tagline;
	const char* chip_appid;
	const char* chip_resolution;
	const char* chip_client;

	const char* updates_title;
	const char* updates_sub;
	const char* settings_title;
	const char* settings_sub;
	const char* save;

	const char* card_display;
	const char* card_graphics;
	const char* card_game;
	const char* card_advanced;

	const char* label_presets;
	const char* label_custom_res;
	const char* label_dx;
	const char* label_language;
	const char* label_install;
	const char* label_extra;

	const char* toggle_console;
	const char* toggle_windowed;
	const char* check_custom;
	const char* unit_pixels;

	// Background card (photo / video).
	const char* card_background;
	const char* bg_photo;
	const char* bg_video;
	const char* label_bg_sound;
	const char* label_bg_video_file;

	const char* play;
	const char* please_wait;
	const char* version_prefix;

	const char* tip_discord;
	const char* tip_telegram;

	const char* status_preparing;
	const char* status_check_launcher;
	const char* status_check_game;
	const char* status_up_to_date;
	const char* status_updates_failed;
	const char* status_saved;
	const char* status_downloading;
	const char* phase_updating_launcher; // download phase line, "Updating Launcher"
	const char* phase_updating_game;     // download phase line, "Updating Game Files"
	const char* status_launching;
	const char* status_game_running;

	const char* status_video_failed;

	const char* detail_launcher; // section header, "Launcher"
	const char* detail_game;     // section header, "Game"
	const char* detail_available;
	const char* detail_installing;
	const char* detail_installed;
	const char* detail_empty;
	const char* badge_new;

	// First-run setup window ("pre-launcher").
	const char* setup_title;
	const char* setup_heading;
	const char* setup_sub;
	const char* setup_folder_label;
	const char* setup_browse;
	const char* setup_install;
	const char* setup_quit;
	const char* setup_shortcut;
	const char* setup_download_note;
	const char* setup_free_prefix;
	const char* setup_error_path;
	const char* setup_error_space;
	const char* setup_installing;
	const char* setup_error_payload;
};

const UiStrings& StringsFor(const std::string& code);

} // namespace se
