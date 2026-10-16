/*
 * Launch.cpp
 */
#include "Launch.h"

#include <vector>

#include "Config.h"
#include "Platform.h"

namespace se {

GameLauncher::~GameLauncher()
{
	if (process_)
		CloseHandle(process_);
}

bool GameLauncher::Start(const Config& config, std::string& error)
{
	if (process_)
	{
		error = "The game is already running.";
		return false;
	}

	const std::string executable = JoinPath(config.game_dir, "hl2_launcher.exe");
	if (!FileExists(executable))
	{
		error = "hl2_launcher.exe was not found in " + config.game_dir;
		return false;
	}

	// CreateProcess requires a writable command line buffer. The first token
	// is the quoted executable, followed by our arguments.
	std::wstring command_line = L"\"" + ToWide(executable) + L"\" " + ToWide(config.LaunchArguments());
	std::vector<wchar_t> command_buffer(command_line.begin(), command_line.end());
	command_buffer.push_back(L'\0');

	const std::wstring working_directory = ToWide(config.game_dir);
	const std::wstring application = ToWide(executable);

	STARTUPINFOW startup = {};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process_info = {};

	const BOOL created = CreateProcessW(
		application.c_str(),
		command_buffer.data(),
		nullptr,
		nullptr,
		FALSE,
		0,
		nullptr,
		working_directory.empty() ? nullptr : working_directory.c_str(),
		&startup,
		&process_info);

	if (!created)
	{
		error = "Windows could not start the game (error " + std::to_string(GetLastError()) + ").";
		return false;
	}

	CloseHandle(process_info.hThread);
	process_ = process_info.hProcess;
	return true;
}

bool GameLauncher::PollRunning()
{
	if (!process_)
		return false;

	DWORD exit_code = 0;
	if (GetExitCodeProcess(process_, &exit_code) && exit_code == STILL_ACTIVE)
		return true;

	CloseHandle(process_);
	process_ = nullptr;
	return false;
}

} // namespace se
