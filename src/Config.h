/*
 * Config.h
 *
 * The launcher's persisted settings: where the game lives, how to launch it,
 * and the versions currently installed. Stored as JSON next to the launcher.
 */
#pragma once

#include <string>
#include <vector>

#include "LauncherNotes.h"

#ifndef SE_UPDATE_BASE_URL
#define SE_UPDATE_BASE_URL "http://185.158.151.89/PowerSiderS/"
#endif

namespace se {

struct Config {
	// Folder that contains hl2_launcher.exe (defaults to the launcher's own
	// folder, which is how the launcher is installed).
	std::string game_dir;

	// Game launch parameters.
	int width = 1440;
	int height = 900;
	int dxlevel = 90;
	std::string language = "english";
	bool console = true;
	bool windowed = false;          // add -windowed (Launch Game As Windowed)
	bool custom_resolution = false; // use width/height instead of the presets
	std::string extra_args;

	// Launcher preferences.
	std::string channel = "stable";

	// Compiled into the launcher and not persisted in launcher_config.json.
	// The address is still public to clients and must be protected server-side.
	std::string update_base_url = SE_UPDATE_BASE_URL;

	// Background artwork: photo (banner.png) or a looping video. The video path
	// is relative to this SELauncher folder unless absolute.
	std::string background_mode = "photo"; // "photo" | "video"
	std::string background_video = "ui/background.mp4";
	bool background_sound = true;

	// Installed versions, compared against the update catalogue. The launcher
	// version starts at the release this build is - SE_LAUNCHER_VERSION in
	// CMakeLists.txt - so a freshly installed launcher does not turn round and
	// download the very release it already contains. A self-update advances it
	// from the swapper's marker.
	std::string launcher_version = LauncherVersion();
	std::string game_version = "1.0.0";

	// Update versions whose notes the user has already opened, so the "NEW"
	// badge stays hidden across restarts. Keys look like "L:1.2.0" (launcher)
	// or "G:1.0.1" (game files).
	std::vector<std::string> seen_updates;

	static Config Load(const std::string& path);
	bool Save(const std::string& path) const;

	// The argument string passed to hl2_launcher.exe (after the exe itself).
	std::string LaunchArguments() const;
};

} // namespace se
