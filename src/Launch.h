/*
 * Launch.h
 *
 * Starts the game's own redirector (hl2_launcher.exe) with the arguments built
 * from the configuration, and lets the caller watch for its exit.
 */
#pragma once

#include <windows.h>

#include <string>

namespace se {

struct Config;

class GameLauncher {
public:
	GameLauncher() = default;
	~GameLauncher();

	GameLauncher(const GameLauncher&) = delete;
	GameLauncher& operator=(const GameLauncher&) = delete;

	// Launches the game. On failure returns false and fills `error` with a
	// message suitable for the UI.
	bool Start(const Config& config, std::string& error);

	// Polls the running game. Returns true while it is still alive and flips
	// to false (releasing the handle) once it has exited.
	bool PollRunning();

	bool IsRunning() const { return process_ != nullptr; }

private:
	HANDLE process_ = nullptr;
};

} // namespace se
