/*
 * Platform.cpp
 */
#include "Platform.h"

#include <windows.h>
#include <shlobj.h>   // SHGetKnownFolderPath + the FOLDERID_* constants
#include <shobjidl.h> // IFileDialog / IShellLink / IPersistFile
#include <wrl/client.h>

#include <cstdio>
#include <vector>

namespace se {

std::string ExeDirectory()
{
	std::string path = ExePath();
	const std::string::size_type slash = path.find_last_of("\\/");
	if (slash != std::string::npos)
		path.erase(slash);
	return path;
}

std::string ExePath()
{
	wchar_t buffer[MAX_PATH] = {};
	const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
	return ToUtf8(std::wstring(buffer, buffer + length));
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

std::string FormatBytes(long long bytes)
{
	static const char* kUnits[] = { "B", "KB", "MB", "GB", "TB" };
	double value = static_cast<double>(bytes);
	int unit = 0;
	while (value >= 1024.0 && unit < 4)
	{
		value /= 1024.0;
		++unit;
	}
	char buffer[64] = {};
	if (unit == 0)
		std::snprintf(buffer, sizeof(buffer), "%.0f %s", value, kUnits[unit]);
	else
		std::snprintf(buffer, sizeof(buffer), "%.1f %s", value, kUnits[unit]);
	return buffer;
}

long long FreeSpaceBytes(const std::string& path)
{
	ULARGE_INTEGER free_bytes = {};
	if (GetDiskFreeSpaceExW(ToWide(path).c_str(), &free_bytes, nullptr, nullptr))
		return static_cast<long long>(free_bytes.QuadPart);
	return -1;
}

// True when `path` exists and a probe file can be created in it.
static bool IsWritableDirectory(const std::string& path)
{
	if (!DirectoryExists(path))
		return false;
	const std::string probe = JoinPath(path, ".sel_write_probe.tmp");
	if (!WriteTextFile(probe, "probe"))
		return false;
	DeleteFileW(ToWide(probe).c_str());
	return true;
}

std::string DefaultGameInstallDir()
{
	// The launcher's canonical install location.
	const std::string target = "C:\\SourceAdvanced";

	// Probe the real target rather than a file in C:\ - Windows lets a standard
	// (non-admin) user create a *folder* at the drive root but not a file there,
	// so the old file probe made installs wrongly fall back to Documents.
	if (DirectoryExists(target) || EnsureDirectory(target))
		return target;

	// No permission to create it at the drive root: fall back to Documents.
	PWSTR documents = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents)))
	{
		const std::string docs = ToUtf8(documents);
		CoTaskMemFree(documents);
		if (IsWritableDirectory(docs))
			return JoinPath(docs, "SourceAdvanced");
	}

	return ExeDirectory();
}

bool PickFolder(const std::string& title, const std::string& initial, std::string& out)
{
	Microsoft::WRL::ComPtr<IFileDialog> dialog;
	if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
		return false;

	DWORD options = 0;
	if (FAILED(dialog->GetOptions(&options)))
		return false;
	options |= FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM;
	if (FAILED(dialog->SetOptions(options)))
		return false;
	dialog->SetTitle(ToWide(title).c_str());

	if (!initial.empty())
	{
		Microsoft::WRL::ComPtr<IShellItem> item;
		if (SUCCEEDED(SHCreateItemFromParsingName(ToWide(initial).c_str(), nullptr, IID_PPV_ARGS(&item))))
			dialog->SetFolder(item.Get());
	}

	// Everything but S_OK means the dialog was dismissed (e.g. ERROR_CANCELLED).
	// Own the dialog by the active launcher window so it is centered on it and
	// stays in front of it.
	if (dialog->Show(GetActiveWindow()) != S_OK)
		return false;

	Microsoft::WRL::ComPtr<IShellItem> result;
	if (FAILED(dialog->GetResult(&result)))
		return false;

	PWSTR path = nullptr;
	if (FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)))
		return false;
	out = ToUtf8(path);
	CoTaskMemFree(path);
	return true;
}

bool CreateDesktopShortcut(const std::string& name, const std::string& target)
{
	PWSTR desktop = nullptr;
	if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)))
		return false;
	const std::wstring desktop_path = desktop;
	CoTaskMemFree(desktop);

	const std::wstring target_wide = ToWide(target);
	const std::wstring shortcut_path = desktop_path + L"\\" + ToWide(name) + L".lnk";

	Microsoft::WRL::ComPtr<IShellLinkW> link;
	if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))))
		return false;

	// Start the shortcut in the folder that owns the executable.
	std::string target_dir = target;
	const std::string::size_type slash = target_dir.find_last_of("\\/");
	if (slash != std::string::npos)
		target_dir.erase(slash);
	else
		target_dir.clear();

	link->SetPath(target_wide.c_str());
	if (!target_dir.empty())
		link->SetWorkingDirectory(ToWide(target_dir).c_str());
	link->SetIconLocation(target_wide.c_str(), 0);

	Microsoft::WRL::ComPtr<IPersistFile> persist;
	if (FAILED(link.As(&persist)))
		return false;
	return SUCCEEDED(persist->Save(shortcut_path.c_str(), TRUE));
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
