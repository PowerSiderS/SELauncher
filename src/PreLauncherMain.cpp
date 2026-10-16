/*
 * PreLauncherMain.cpp - Source Advanced installer ("pre-launcher")
 *
 * A small standalone program that installs SELauncher.exe + the SELauncher/
 * assets into a folder of the user's choosing and then starts the launcher.
 * It shares the RmlUi/D3D11 shell with the launcher so the very first window
 * already matches the final product.
 */
#include <windows.h>

#include <string>
#include <vector>

#include "Platform.h"
#include "Assets.h"
#include "PreLauncher.h"
#include "RmlUi_Platform_Win32.h"
#include "RenderInterface_D3D11.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/StyleTypes.h>
#include <RmlUi/Core/Types.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace {

SystemInterface_Win32 g_system_interface;
RenderInterface_D3D11 g_render_interface;

std::vector<std::vector<Rml::byte>> g_font_face_data; // valid until Rml::Shutdown
se::EmbeddedAssetFileInterface g_asset_file_interface;

// Same bundled faces the launcher uses, read from this installer's resources.
void LoadFontFile(const std::string& path, const char* family, int weight, bool fallback_face = false)
{
	std::vector<unsigned char> data;
	if (!se::ReadAsset(path, data))
	{
		std::string disk_data;
		if (!se::ReadTextFile(path, disk_data))
		{
			OutputDebugStringA(("Missing font file: " + path + "\n").c_str());
			return;
		}
		data.assign(disk_data.begin(), disk_data.end());
	}

	g_font_face_data.emplace_back(data.begin(), data.end());

	if (!Rml::LoadFontFace(g_font_face_data.back().data(), static_cast<int>(data.size()), family,
			Rml::Style::FontStyle::Normal, static_cast<Rml::Style::FontWeight>(weight), fallback_face))
	{
		OutputDebugStringA(("Failed to register font face " + path + "\n").c_str());
	}
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
	// COM is needed by the folder picker and the WIC image decoder.
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	se::SetAssetModule(GetModuleHandleW(nullptr));

	// Per-monitor DPI awareness (fall back on older Windows).
	{
		HMODULE user32 = LoadLibraryA("user32.dll");
		if (user32)
		{
			using SetDpiFn = BOOL(WINAPI*)(HANDLE);
			if (auto set_dpi = reinterpret_cast<SetDpiFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")))
				set_dpi(reinterpret_cast<HANDLE>(-4)); // PER_MONITOR_AWARE_V2
			else
				SetProcessDPIAware();
		}
	}

	Rml::SetSystemInterface(&g_system_interface);
	Rml::SetRenderInterface(&g_render_interface);
	Rml::SetFileInterface(&g_asset_file_interface);

	if (!Rml::Initialise())
	{
		MessageBoxW(nullptr, L"Failed to initialise RmlUi.", L"Source Advanced Setup", MB_ICONERROR);
		CoUninitialize();
		return 1;
	}

	const std::string font_dir = "ui/fonts";

	LoadFontFile(font_dir + "/Rajdhani-Light.ttf", "Rajdhani", 300);
	LoadFontFile(font_dir + "/Rajdhani-Regular.ttf", "Rajdhani", 400);
	LoadFontFile(font_dir + "/Rajdhani-Medium.ttf", "Rajdhani", 500);
	LoadFontFile(font_dir + "/Rajdhani-SemiBold.ttf", "Rajdhani", 600);
	LoadFontFile(font_dir + "/Rajdhani-Bold.ttf", "Rajdhani", 700);

	LoadFontFile(font_dir + "/Barlow-Regular.ttf", "Barlow", 400);
	LoadFontFile(font_dir + "/Barlow-Medium.ttf", "Barlow", 500);
	LoadFontFile(font_dir + "/Barlow-SemiBold.ttf", "Barlow", 600);
	LoadFontFile(font_dir + "/Barlow-Bold.ttf", "Barlow", 700);

	// System symbol face for glyphs the bundled families lack, plus Windows
	// fallbacks so Русский (Cyrillic) and 简体中文 (CJK) resolve. Missing files
	// are ignored.
	LoadFontFile("C:/Windows/Fonts/seguisym.ttf", "Segoe UI Symbol", 400, true);
	LoadFontFile("C:/Windows/Fonts/segoeui.ttf", "Segoe UI", 400, true);
	LoadFontFile("C:/Windows/Fonts/msyh.ttc", "Microsoft YaHei", 400, true);
	LoadFontFile("C:/Windows/Fonts/simsun.ttc", "SimSun", 400, true);

	se::RunPreLauncher(g_system_interface, g_render_interface);

	Rml::Shutdown();
	g_render_interface.Shutdown();
	g_font_face_data.clear();
	CoUninitialize();

	return 0;
}
