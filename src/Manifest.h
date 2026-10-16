/*
 * Manifest.h
 *
 * The "git tree" of the update system. A manifest lists every game file with
 * its size and SHA-256; the launcher compares it against the local folder and
 * downloads only what differs. A separate install-state file records what was
 * last installed so unchanged files are not re-hashed every launch (the local
 * equivalent of git's index) and so removed files can be pruned.
 */
#pragma once

#include <string>
#include <vector>

namespace se {

// Which bundle an update pass is installing. The two kinds share the manifest
// format but have opposite ownership rules: a game pass must never touch the
// launcher's own files, and a launcher pass must be allowed to replace them.
enum class UpdateKind {
	Game,
	Launcher,
};

struct ManifestEntry {
	std::string path; // relative to the game folder, forward slashes
	long long size = 0;
	std::string sha256;
};

struct Manifest {
	std::string version;
	std::string base; // optional sub-path the files live under on the server
	std::vector<ManifestEntry> files;
};

// Parses {"version":..,"base":..,"files":[{"path":..,"size":..,"sha256":..}]}.
bool ParseManifest(const std::string& json_text, Manifest& out, std::string& error);

struct StateEntry {
	std::string path;
	long long size = 0;
	std::string mtime; // raw FILETIME as a decimal string (no precision loss)
	std::string sha256;
};

struct InstallState {
	std::string version;
	std::vector<StateEntry> files;
};

bool LoadState(const std::string& path, InstallState& out);
bool SaveState(const std::string& path, const InstallState& state);

// Paths the updater must never download, overwrite or delete for a given kind.
// For a game pass these are the launcher's own files (SELauncher.exe,
// SELauncher/, runtime config); for a launcher pass they are only the runtime
// state files and the staging folder the bundle is assembled in.
bool IsIgnoredPath(const std::string& rel, UpdateKind kind = UpdateKind::Game);

// Rejects absolute paths, drive letters and "..", so a malicious manifest
// cannot write outside the game folder.
bool IsSafeRelativePath(const std::string& rel);

} // namespace se
