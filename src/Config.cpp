/*
 * Config.cpp
 */
#include "Config.h"

#include <cstdio>

#include "Json.h"
#include "Platform.h"

namespace se {

Config Config::Load(const std::string& path)
{
	Config config;
	config.game_dir = ExeDirectory();

	std::string text;
	if (!ReadTextFile(path, text))
		return config;

	Json root;
	if (!Json::Parse(text, root) || !root.IsObject())
		return config;

	config.game_dir = root["game_dir"].AsString(config.game_dir);
	if (config.game_dir.empty())
		config.game_dir = ExeDirectory();

	// The launcher is installed beside the game - the installer copies it into
	// the chosen folder - so hl2_launcher.exe sitting next to our own exe is
	// proof of where the game actually is. A saved game_dir can still name
	// somewhere else (a build output folder, or the old home before the
	// launcher was moved) and then every launch ends in "hl2_launcher.exe was
	// not found" even though the file is right there. Trust the folder that
	// demonstrably holds the game over a path that holds nothing.
	if (!FileExists(JoinPath(config.game_dir, "hl2_launcher.exe")) &&
		FileExists(JoinPath(ExeDirectory(), "hl2_launcher.exe")))
	{
		config.game_dir = ExeDirectory();
	}

	config.width = root["width"].AsInt(config.width);
	config.height = root["height"].AsInt(config.height);
	config.dxlevel = root["dxlevel"].AsInt(config.dxlevel);
	config.language = root["language"].AsString(config.language);
	config.console = root["console"].AsBool(config.console);
	config.windowed = root["windowed"].AsBool(config.windowed);
	config.custom_resolution = root["custom_resolution"].AsBool(config.custom_resolution);
	config.extra_args = root["extra_args"].AsString(config.extra_args);

	config.channel = root["channel"].AsString(config.channel);
	config.update_base_url = root["update_base_url"].AsString(config.update_base_url);
	config.launcher_version = root["launcher_version"].AsString(config.launcher_version);
	config.game_version = root["game_version"].AsString(config.game_version);

	config.seen_updates.clear();
	const Json& seen = root["seen_updates"];
	if (seen.IsArray())
	{
		for (std::size_t i = 0; i < seen.Size(); ++i)
		{
			const std::string key = seen[i].AsString();
			if (!key.empty())
				config.seen_updates.push_back(key);
		}
	}

	config.background_mode = root["background_mode"].AsString(config.background_mode);
	if (config.background_mode != "photo" && config.background_mode != "video")
		config.background_mode = "photo";
	config.background_video = root["background_video"].AsString(config.background_video);
	config.background_sound = root["background_sound"].AsBool(config.background_sound);

	// Guard against nonsensical values from a hand-edited file.
	if (config.width < 320) config.width = 320;
	if (config.height < 200) config.height = 200;
	if (config.dxlevel < 70) config.dxlevel = 70;

	return config;
}

bool Config::Save(const std::string& path) const
{
	Json root = Json::MakeObject();
	root["game_dir"] = game_dir;
	root["width"] = width;
	root["height"] = height;
	root["dxlevel"] = dxlevel;
	root["language"] = language;
	root["console"] = console;
	root["windowed"] = windowed;
	root["custom_resolution"] = custom_resolution;
	root["extra_args"] = extra_args;
	root["channel"] = channel;
	root["update_base_url"] = update_base_url;
	root["launcher_version"] = launcher_version;
	root["game_version"] = game_version;

	Json seen = Json::MakeArray();
	for (const std::string& key : seen_updates)
		seen.Push(key);
	root["seen_updates"] = seen;
	root["background_mode"] = background_mode;
	root["background_video"] = background_video;
	root["background_sound"] = background_sound;

	return WriteTextFile(path, root.Dump(2) + "\n");
}

std::string Config::LaunchArguments() const
{
	std::string arguments = "-game cstrike";
	arguments += " -language " + language;
	if (console)
		arguments += " -console";
	if (windowed)
		arguments += " -windowed";

	char buffer[64];
	std::snprintf(buffer, sizeof(buffer), " -dxlevel %d -w %d -h %d", dxlevel, width, height);
	arguments += buffer;

	if (!extra_args.empty())
	{
		arguments += " ";
		arguments += extra_args;
	}
	return arguments;
}

} // namespace se
