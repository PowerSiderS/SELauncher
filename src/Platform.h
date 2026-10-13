/*
 * Platform.h
 *
 * Thin Win32 helpers: executable paths, UTF-8 file I/O and small string
 * utilities. Everything else in the launcher is platform-neutral.
 */
#pragma once

#include <string>

namespace se {

// Directory containing the running executable, without a trailing separator.
std::string ExeDirectory();

// Full path to the running executable.
std::string ExePath();

// Joins two path fragments with a single backslash.
std::string JoinPath(const std::string& base, const std::string& leaf);

bool FileExists(const std::string& path);
bool DirectoryExists(const std::string& path);

// Creates `path` and all missing parents. Returns true if it exists afterwards.
bool EnsureDirectory(const std::string& path);

// Reads/writes a whole file as UTF-8. Writes are atomic-ish (write + replace).
bool ReadTextFile(const std::string& path, std::string& contents);
bool WriteTextFile(const std::string& path, const std::string& contents);

std::wstring ToWide(const std::string& utf8);
std::string ToUtf8(const std::wstring& wide);

// Formats a size in kilobytes as e.g. "512 KB" or "1.4 MB".
std::string FormatSize(long long kilobytes);

// Formats a size in bytes as e.g. "512 B" or "1.4 GB".
std::string FormatBytes(long long bytes);

// Free space on the volume containing `path`, in bytes, or -1 on failure.
long long FreeSpaceBytes(const std::string& path);

// A sensible default game-data folder: `C:\Games\Source Advanced` when that
// root exists and is writable, otherwise `Documents\Source Advanced`.
std::string DefaultGameInstallDir();

// Opens the native folder picker, initially showing `initial` when it exists.
// Returns true and writes the chosen absolute path to `out`, or false when the
// user cancels. `title` is the dialog title.
bool PickFolder(const std::string& title, const std::string& initial, std::string& out);

// Creates a desktop shortcut named `name` (no extension) that launches `target`,
// reusing the target's icon. True on success.
bool CreateDesktopShortcut(const std::string& name, const std::string& target);

// Escapes the five characters that are significant inside RML/XML text.
std::string EscapeMarkup(const std::string& text);

} // namespace se
