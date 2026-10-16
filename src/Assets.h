#pragma once

#include <windows.h>
#include <RmlUi/Core/FileInterface.h>

#include <string>
#include <vector>

namespace se {

// Asset resources live in SELauncherAssets.dll in the installed launcher, and
// in PreLauncher.exe for the installer UI. The resource module must stay loaded
// until Rml::Shutdown() has completed.
bool ReadResource(HMODULE module, const wchar_t* name, const wchar_t* type,
	std::vector<unsigned char>& bytes);
bool ReadAsset(const std::string& path, std::vector<unsigned char>& bytes);
bool ExtractAssetToTemp(const std::string& path, std::string& output_path);
void SetAssetModule(HMODULE module);

class EmbeddedAssetFileInterface final : public Rml::FileInterface {
public:
	Rml::FileHandle Open(const Rml::String& path) override;
	void Close(Rml::FileHandle file) override;
	size_t Read(void* buffer, size_t size, Rml::FileHandle file) override;
	bool Seek(Rml::FileHandle file, long offset, int origin) override;
	size_t Tell(Rml::FileHandle file) override;
};

} // namespace se
