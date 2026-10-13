/*
 * main.cpp - SE Launcher
 *
 * A frameless Win32 shell driving RmlUi 5.1 through the custom Direct3D 11
 * renderer. Window metrics, chrome and the whole look live in resources/ui.
 */
#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

#include "App.h"
#include "Platform.h"
#include "RmlUi_Platform_Win32.h"
#include "RenderInterface_D3D11.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/StyleTypes.h>
#include <RmlUi/Core/Types.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace {

// ---------------------------------------------------------------------------
// Window metrics. The drag/social/controls constants mirror the top-bar layout
// in launcher.css and must stay in sync with it.
// ---------------------------------------------------------------------------
constexpr int kWindowWidth = 890;
constexpr int kWindowHeight = 500;

constexpr int kTopBarHeight = 46;
constexpr int kWinControlsWidth = 92; // two 46px buttons
constexpr int kSocialLeft = 14;       // social links now sit in the top-left
constexpr int kSocialRight = 82;      // two 30px buttons with an 8px gap

HWND g_window = nullptr;
Rml::Context* g_context = nullptr;
se::App* g_app = nullptr;
bool g_running = true;

SystemInterface_Win32 g_system_interface;
RenderInterface_D3D11 g_render_interface;

std::vector<std::vector<Rml::byte>> g_font_face_data; // valid until Rml::Shutdown

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------
std::string DocumentPath()
{
	return se::ExeDirectory() + "/SELauncher/ui/index.rml";
}

// ---------------------------------------------------------------------------
// Fonts: bundled Rajdhani (display/labels) and Barlow (body), with the Windows
// symbol face as a fallback for glyphs such as the play arrow.
// ---------------------------------------------------------------------------
void LoadFontFile(const std::string& path, const char* family, int weight, bool fallback_face = false)
{
	std::string data;
	if (!se::ReadTextFile(path, data))
	{
		OutputDebugStringA(("Missing font file: " + path + "\n").c_str());
		return;
	}

	g_font_face_data.emplace_back(data.begin(), data.end());

	if (!Rml::LoadFontFace(g_font_face_data.back().data(), static_cast<int>(data.size()), family,
			Rml::Style::FontStyle::Normal, static_cast<Rml::Style::FontWeight>(weight), fallback_face))
	{
		OutputDebugStringA(("Failed to register font face " + path + "\n").c_str());
	}
}

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------
LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param)
{
	switch (message)
	{
	case WM_NCHITTEST:
	{
		POINT client = { static_cast<short>(LOWORD(l_param)), static_cast<short>(HIWORD(l_param)) };
		ScreenToClient(hwnd, &client);

		RECT rc = {};
		GetClientRect(hwnd, &rc);

		if (client.y < kTopBarHeight)
		{
			const bool over_controls = client.x >= rc.right - kWinControlsWidth;
			const bool over_social = client.x >= kSocialLeft && client.x < kSocialRight;
			if (!over_controls && !over_social)
				return HTCAPTION;
		}
		return DefWindowProcW(hwnd, message, w_param, l_param);
	}

	case WM_CLOSE:
	{
		g_running = false;
		DestroyWindow(hwnd);
		return 0;
	}

	case WM_DESTROY:
	{
		PostQuitMessage(0);
		return 0;
	}

	default:
		break;
	}

	RmlWin32::WindowProcedure(g_context, hwnd, message, w_param, l_param);
	return DefWindowProcW(hwnd, message, w_param, l_param);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int)
{
	// The launcher is a single-instance application: the window is centered and
	// frameless, so a second copy lands at the exact same spot and stacks on top
	// of the first. With a video background that looks like the clip playing
	// twice before one window wins the z-order. Only one launcher may run: if a
	// copy already owns the instance, surface its window and let this one exit.
	HANDLE instance_mutex = CreateMutexW(nullptr, FALSE, L"Local\\SELauncher_SingleInstance_v1");
	if (instance_mutex != nullptr && GetLastError() == ERROR_ALREADY_EXISTS)
	{
		// A fast double-click can race the first window's creation, so give it
		// a moment to appear before bringing it to the front.
		HWND existing = nullptr;
		for (int attempt = 0; attempt < 24 && existing == nullptr; ++attempt)
		{
			existing = FindWindowW(L"SELauncherWindowClass", nullptr);
			if (existing == nullptr)
				Sleep(50);
		}
		if (existing != nullptr)
		{
			if (IsIconic(existing))
				ShowWindow(existing, SW_RESTORE);
			SetForegroundWindow(existing);
		}
		CloseHandle(instance_mutex);
		return 0;
	}

	// COM is needed by the WIC image decoder in the render interface.
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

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

	// -- Window class -------------------------------------------------------
	WNDCLASSEXW wc = {};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
	wc.lpfnWndProc = WindowProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
	wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
	wc.hIconSm = LoadIconW(hInstance, MAKEINTRESOURCEW(1));
	wc.lpszClassName = L"SELauncherWindowClass";
	if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
	{
		MessageBoxW(nullptr, L"Could not register the window class.", L"SE Launcher", MB_ICONERROR);
		return 1;
	}

	// -- RmlUi core + fonts --------------------------------------------------
	// Neither Rml::Initialise() nor the font faces need a D3D device, so they
	// run before the launcher window exists.
	Rml::SetSystemInterface(&g_system_interface);
	Rml::SetRenderInterface(&g_render_interface);

	if (!Rml::Initialise())
	{
		MessageBoxW(nullptr, L"Failed to initialise RmlUi.", L"SE Launcher", MB_ICONERROR);
		return 1;
	}

	const std::string font_dir = se::ExeDirectory() + "/SELauncher/ui/fonts";

	LoadFontFile(font_dir + "/Rajdhani-Light.ttf", "Rajdhani", 300);
	LoadFontFile(font_dir + "/Rajdhani-Regular.ttf", "Rajdhani", 400);
	LoadFontFile(font_dir + "/Rajdhani-Medium.ttf", "Rajdhani", 500);
	LoadFontFile(font_dir + "/Rajdhani-SemiBold.ttf", "Rajdhani", 600);
	LoadFontFile(font_dir + "/Rajdhani-Bold.ttf", "Rajdhani", 700);

	LoadFontFile(font_dir + "/Barlow-Regular.ttf", "Barlow", 400);
	LoadFontFile(font_dir + "/Barlow-Medium.ttf", "Barlow", 500);
	LoadFontFile(font_dir + "/Barlow-SemiBold.ttf", "Barlow", 600);
	LoadFontFile(font_dir + "/Barlow-Bold.ttf", "Barlow", 700);

	// System symbol face, used only for glyphs the bundled families lack.
	LoadFontFile("C:/Windows/Fonts/seguisym.ttf", "Segoe UI Symbol", 400, true);

	// Broader Windows fallbacks so Русский (Cyrillic) and 简体中文 (CJK) glyphs
	// resolve. Missing files are ignored, so the launcher still runs without them.
	LoadFontFile("C:/Windows/Fonts/segoeui.ttf", "Segoe UI", 400, true);
	LoadFontFile("C:/Windows/Fonts/msyh.ttc", "Microsoft YaHei", 400, true);
	LoadFontFile("C:/Windows/Fonts/simsun.ttc", "SimSun", 400, true);

	// -- Main window ---------------------------------------------------------
	// The install folder is chosen by the standalone pre-launcher, which also
	// copies this program into place; the launcher itself only ever runs.
	const int screen_w = GetSystemMetrics(SM_CXSCREEN);
	const int screen_h = GetSystemMetrics(SM_CYSCREEN);
	const int pos_x = (screen_w - kWindowWidth) / 2;
	const int pos_y = (screen_h - kWindowHeight) / 2;

	g_window = CreateWindowExW(0, wc.lpszClassName, L"Source Advanced Launcher", WS_POPUP, pos_x, pos_y,
		kWindowWidth, kWindowHeight, nullptr, nullptr, hInstance, nullptr);
	if (!g_window)
	{
		MessageBoxW(nullptr, L"Could not create the launcher window.", L"SE Launcher", MB_ICONERROR);
		return 1;
	}

	// A plain WS_POPUP window has no non-client frame, so the Direct3D content
	// is drawn opaque; CS_DROPSHADOW (set on the class above) provides the
	// desktop shadow without the glass compositing DwmExtendFrameIntoClientArea
	// would introduce.
	ShowWindow(g_window, SW_SHOW);

	g_system_interface.SetWindow(g_window);

	if (!g_render_interface.Initialise(g_window, kWindowWidth, kWindowHeight))
	{
		MessageBoxW(nullptr, L"Failed to initialise the Direct3D 11 renderer.", L"SE Launcher", MB_ICONERROR);
		return 1;
	}

	g_context = Rml::CreateContext("main", Rml::Vector2i(kWindowWidth, kWindowHeight));
	if (!g_context)
	{
		MessageBoxW(nullptr, L"Failed to create the RmlUi context.", L"SE Launcher", MB_ICONERROR);
		return 1;
	}

	// Ease wheel scrolling (update list/detail) instead of snapping.
	g_context->SetDefaultScrollBehavior(Rml::ScrollBehavior::Smooth, 0.9f);

	Rml::ElementDocument* document = g_context->LoadDocument(DocumentPath());
	if (!document)
	{
		MessageBoxW(nullptr, L"Could not load the launcher UI (SELauncher/ui/index.rml).", L"SE Launcher", MB_ICONERROR);
		return 1;
	}
	document->Show();
	document->Focus();

	// -- Application ---------------------------------------------------------
	se::App app(g_window, document, &g_render_interface);
	g_app = &app;
	app.Start();

	// -- Main loop -----------------------------------------------------------
	LARGE_INTEGER frequency = {};
	LARGE_INTEGER previous = {};
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&previous);

	MSG msg = {};
	while (g_running)
	{
		while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
		{
			if (msg.message == WM_QUIT)
			{
				g_running = false;
				break;
			}
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}

		if (!g_running)
			break;

		LARGE_INTEGER now = {};
		QueryPerformanceCounter(&now);
		const double delta = static_cast<double>(now.QuadPart - previous.QuadPart) / static_cast<double>(frequency.QuadPart);
		previous = now;

		g_app->Update(delta);
		g_context->Update();
		g_render_interface.BeginFrame();
		g_render_interface.DrawBackdrop();
		g_context->Render();
		g_render_interface.PresentFrame();
	}

	// -- Shutdown ------------------------------------------------------------
	g_app = nullptr;
	g_context = nullptr; // Rml::Shutdown destroys the context and its documents
	Rml::Shutdown();
	g_render_interface.Shutdown();
	g_font_face_data.clear();
	CoUninitialize();

	return 0;
}
