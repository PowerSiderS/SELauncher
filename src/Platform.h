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

// Escapes the five characters that are significant inside RML/XML text.
std::string EscapeMarkup(const std::string& text);

} // namespace se
