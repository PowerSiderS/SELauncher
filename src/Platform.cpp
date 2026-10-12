/*
 * Platform.cpp
 */
#include "Platform.h"

#include <windows.h>

#include <cstdio>
#include <vector>

namespace se {

std::string ExeDirectory()
{
	wchar_t buffer[MAX_PATH] = {};
	const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
	std::wstring path(buffer, buffer + length);
	const std::wstring::size_type slash = path.find_last_of(L"\\/");
	if (slash != std::wstring::npos)
		path.erase(slash);
	return ToUtf8(path);
}

std::string JoinPath(const std::string& base, const std::string& leaf)
{
	if (base.empty())
		return leaf;
	if (leaf.empty())
		return base;
	std::string result = base;
	const char last = result.back();
	if (last != '\\' && last != '/')
		result.push_back('\\');
	result += leaf;
	return result;
}

bool FileExists(const std::string& path)
{
	const DWORD attributes = GetFileAttributesW(ToWide(path).c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool DirectoryExists(const std::string& path)
{
	const DWORD attributes = GetFileAttributesW(ToWide(path).c_str());
	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool EnsureDirectory(const std::string& path)
{
	if (path.empty())
		return false;
	if (DirectoryExists(path))
		return true;

	// Create parents first.
	const std::string::size_type slash = path.find_last_of("\\/");
	if (slash != std::string::npos)
		EnsureDirectory(path.substr(0, slash));

	return CreateDirectoryW(ToWide(path).c_str(), nullptr) != 0 || DirectoryExists(path);
}

bool ReadTextFile(const std::string& path, std::string& contents)
{
	FILE* file = nullptr;
	if (_wfopen_s(&file, ToWide(path).c_str(), L"rb") != 0 || !file)
		return false;

	std::fseek(file, 0, SEEK_END);
	const long size = std::ftell(file);
	std::fseek(file, 0, SEEK_SET);
	if (size < 0)
	{
		std::fclose(file);
		return false;
	}

	contents.resize(static_cast<std::size_t>(size));
	const std::size_t read = size > 0 ? std::fread(&contents[0], 1, static_cast<std::size_t>(size), file) : 0;
	std::fclose(file);
	contents.resize(read);
	return true;
}

bool WriteTextFile(const std::string& path, const std::string& contents)
{
	FILE* file = nullptr;
	if (_wfopen_s(&file, ToWide(path).c_str(), L"wb") != 0 || !file)
		return false;

	const std::size_t written = contents.empty() ? 0 : std::fwrite(contents.data(), 1, contents.size(), file);
	std::fclose(file);
	return written == contents.size();
}

std::wstring ToWide(const std::string& utf8)
{
	if (utf8.empty())
		return std::wstring();
	const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
	std::wstring wide(static_cast<std::size_t>(length), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), &wide[0], length);
	return wide;
}

std::string ToUtf8(const std::wstring& wide)
{
	if (wide.empty())
		return std::string();
	const int length = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
	std::string utf8(static_cast<std::size_t>(length), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), &utf8[0], length, nullptr, nullptr);
	return utf8;
}

std::string FormatSize(long long kilobytes)
{
	char buffer[64];
	if (kilobytes >= 1024)
		std::snprintf(buffer, sizeof(buffer), "%.1f MB", static_cast<double>(kilobytes) / 1024.0);
	else
		std::snprintf(buffer, sizeof(buffer), "%lld KB", kilobytes);
	return buffer;
}

std::string EscapeMarkup(const std::string& text)
{
	std::string out;
	out.reserve(text.size());
	for (const char ch : text)
	{
		switch (ch)
		{
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		case '\'': out += "&#39;"; break;
		default: out.push_back(ch); break;
		}
	}
	return out;
}

} // namespace se
