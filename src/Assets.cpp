#include "Assets.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "Platform.h"

namespace se {
namespace {

HMODULE g_asset_module = nullptr;

struct MemoryFile {
	std::vector<unsigned char> bytes;
	size_t cursor = 0;
};

std::string ResourceName(std::string path)
{
	std::replace(path.begin(), path.end(), '\\', '/');
	while (path.compare(0, 2, "./") == 0)
		path.erase(0, 2);
	while (!path.empty() && path.front() == '/')
		path.erase(path.begin());
	return path;
}

} // namespace

bool ReadResource(HMODULE module, const wchar_t* name, const wchar_t* type,
	std::vector<unsigned char>& bytes)
{
	bytes.clear();
	if (!module || !name || !type)
		return false;

	const HRSRC resource = FindResourceW(module, name, type);
	if (!resource)
		return false;
	const DWORD size = SizeofResource(module, resource);
	const HGLOBAL loaded = LoadResource(module, resource);
	const void* data = loaded ? LockResource(loaded) : nullptr;
	if (!data || size == 0)
		return false;
	const auto* first = static_cast<const unsigned char*>(data);
	bytes.assign(first, first + size);
	return true;
}

bool ReadAsset(const std::string& path, std::vector<unsigned char>& bytes)
{
	const std::wstring logical_name = ToWide(ResourceName(path));
	if (logical_name.empty())
		return false;
	// RC stores the quotes around a string resource identifier as part of its
	// name, so lookup must include them as well.
	const std::wstring resource_name = L"\"" + logical_name + L"\"";
	return ReadResource(g_asset_module, resource_name.c_str(), MAKEINTRESOURCEW(10), bytes);
}

void SetAssetModule(HMODULE module)
{
	g_asset_module = module;
}

bool ExtractAssetToTemp(const std::string& path, std::string& output_path)
{
	std::vector<unsigned char> bytes;
	if (!ReadAsset(path, bytes))
		return false;

	wchar_t temp_dir[MAX_PATH] = {};
	const DWORD length = GetTempPathW(_countof(temp_dir), temp_dir);
	if (length == 0 || length >= _countof(temp_dir))
		return false;

	std::wstring folder = temp_dir;
	if (folder.back() != L'\\')
		folder.push_back(L'\\');
	folder += L"SELauncher";
	if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS)
		return false;

	const std::wstring destination = folder + L"\\background.mp4";
	HANDLE file = CreateFileW(destination.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
		CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return false;

	DWORD written = 0;
	const bool success = bytes.size() <= MAXDWORD &&
		WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
	CloseHandle(file);
	if (!success) {
		DeleteFileW(destination.c_str());
		return false;
	}
	output_path = ToUtf8(destination);
	return true;
}

Rml::FileHandle EmbeddedAssetFileInterface::Open(const Rml::String& path)
{
	std::unique_ptr<MemoryFile> file(new (std::nothrow) MemoryFile());
	if (!file || !ReadAsset(path, file->bytes))
		return 0;
	return reinterpret_cast<Rml::FileHandle>(file.release());
}

void EmbeddedAssetFileInterface::Close(Rml::FileHandle file)
{
	delete reinterpret_cast<MemoryFile*>(file);
}

size_t EmbeddedAssetFileInterface::Read(void* buffer, size_t size, Rml::FileHandle handle)
{
	auto* file = reinterpret_cast<MemoryFile*>(handle);
	if (!file || !buffer || size == 0 || file->cursor >= file->bytes.size())
		return 0;
	const size_t count = (std::min)(size, file->bytes.size() - file->cursor);
	std::memcpy(buffer, file->bytes.data() + file->cursor, count);
	file->cursor += count;
	return count;
}

bool EmbeddedAssetFileInterface::Seek(Rml::FileHandle handle, long offset, int origin)
{
	auto* file = reinterpret_cast<MemoryFile*>(handle);
	if (!file)
		return false;
	long long base = 0;
	switch (origin) {
	case SEEK_SET: base = 0; break;
	case SEEK_CUR: base = static_cast<long long>(file->cursor); break;
	case SEEK_END: base = static_cast<long long>(file->bytes.size()); break;
	default: return false;
	}
	const long long next = base + offset;
	if (next < 0 || static_cast<unsigned long long>(next) > file->bytes.size())
		return false;
	file->cursor = static_cast<size_t>(next);
	return true;
}

size_t EmbeddedAssetFileInterface::Tell(Rml::FileHandle handle)
{
	const auto* file = reinterpret_cast<const MemoryFile*>(handle);
	return file ? file->cursor : 0;
}

} // namespace se
