/*
 * PreLauncher.cpp
 *
 * See PreLauncher.h. A small frameless window (its own D3D11 render interface
 * and RmlUi context) that installs the launcher into a folder chosen by the
 * user, then starts it.
 */
#include "PreLauncher.h"

#include <windows.h>
#include <shellapi.h> // ShellExecuteW

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/Types.h>

#include "Config.h"
#include "Localization.h"
#include "Platform.h"
#include "RenderInterface_D3D11.h"
#include "RmlUi_Platform_Win32.h"

namespace se {

namespace {

constexpr int kSetupWidth = 560;
constexpr int kSetupHeight = 340;

// Top strip that drags the window; the close button keeps its own clicks.
constexpr int kTopBarHeight = 40;
constexpr int kCloseButtonWidth = 40;

// Friendly lower bound for the installed game, used by the free-space check.
constexpr long long kRequiredSpaceBytes = 2LL * 1024 * 1024 * 1024; // 2 GB

// Names used for the payload that ships next to the installer.
constexpr const char* kPayloadExeName = "SELauncher.exe";
constexpr const char* kPayloadAssetsDir = "SELauncher";
constexpr const char* kConfigFileName = "launcher_config.json";
constexpr const char* kShortcutName = "Source Advanced";

HWND g_window = nullptr;
Rml::Context* g_context = nullptr;
Rml::ElementDocument* g_document = nullptr;
bool g_running = false;

// One file to copy from the payload folder into the chosen target folder.
struct InstallFile
{
	std::string from;
	std::string to;
	long long size = 0;
};

struct InstallState
{
	std::string folder;     // chosen target folder
	bool shortcut = true;   // create the desktop shortcut
	bool completed = false; // install finished and the launcher was started

	// Copy progress.
	bool installing = false;
	std::vector<InstallFile> files;
	std::size_t next_file = 0;
	long long total_bytes = 0;
	long long done_bytes = 0;
};

InstallState g_state;

// Use the Windows UI language so the very first window already speaks the
// user's language (the main launcher then takes over from the saved config).
const UiStrings& SetupStrings()
{
	switch (PRIMARYLANGID(GetUserDefaultUILanguage()))
	{
	case LANG_CHINESE: return StringsFor("schinese");
	case LANG_PORTUGUESE: return StringsFor("portuguese");
	case LANG_RUSSIAN: return StringsFor("russian");
	default: return StringsFor("english");
	}
}

// Mirrors App::SetText: escape the text and assign it as the element's value,
// which skips RmlUi's markup re-parse.
void SetText(Rml::ElementDocument* document, const char* id, const std::string& text)
{
	if (!document)
		return;
	Rml::Element* element = document->GetElementById(id);
	if (!element)
		return;
	const Rml::String escaped = EscapeMarkup(text);
	if (Rml::ElementText* text_element = dynamic_cast<Rml::ElementText*>(element->GetFirstChild()))
		text_element->SetText(escaped);
	else
		element->SetInnerRML(escaped);
}

void SetText(const char* id, const std::string& text)
{
	SetText(g_document, id, text);
}

void SyncShortcut(Rml::ElementDocument* document)
{
	if (document)
		if (Rml::Element* element = document->GetElementById("setup-shortcut"))
			element->SetClass("on", g_state.shortcut);
}

// ---------------------------------------------------------------------------
// Path / file helpers
// ---------------------------------------------------------------------------
std::string ParentDirectory(const std::string& path)
{
	const std::string::size_type slash = path.find_last_of("\\/");
	return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

std::string LeafName(const std::string& path)
{
	const std::string::size_type slash = path.find_last_of("\\/");
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

long long FileSizeBytes(const std::string& path)
{
	WIN32_FILE_ATTRIBUTE_DATA data = {};
	if (GetFileAttributesExW(ToWide(path).c_str(), GetFileExInfoStandard, &data))
		return (static_cast<long long>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
	return 0;
}

// Case-insensitive comparison of two folder paths, ignoring trailing slashes.
bool SameFolder(const std::string& a, const std::string& b)
{
	std::string left = a;
	std::string right = b;
	while (!left.empty() && (left.back() == '\\' || left.back() == '/'))
		left.pop_back();
	while (!right.empty() && (right.back() == '\\' || right.back() == '/'))
		right.pop_back();
	return _stricmp(left.c_str(), right.c_str()) == 0;
}

// Collects every file under `from_root`, mapping each to `to_root`. Sizes add
// to `total`. Files are appended to `out` in directory order.
void EnumerateFiles(const std::string& from_root, const std::string& to_root,
	std::vector<InstallFile>& out, long long& total)
{
	const std::wstring pattern = ToWide(JoinPath(from_root, "*"));
	WIN32_FIND_DATAW find = {};
	HANDLE handle = FindFirstFileW(pattern.c_str(), &find);
	if (handle == INVALID_HANDLE_VALUE)
		return;

	do
	{
		const std::wstring wide_name = find.cFileName;
		if (wide_name == L"." || wide_name == L"..")
			continue;

		const std::string leaf = ToUtf8(wide_name);
		const std::string from = JoinPath(from_root, leaf);
		const std::string to = JoinPath(to_root, leaf);

		if (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			EnumerateFiles(from, to, out, total);
			continue;
		}

		// Never install a saved config: the installer writes a fresh one with
		// the chosen folder so the launcher starts cleanly.
		if (leaf == kConfigFileName)
			continue;

		const long long size = (static_cast<long long>(find.nFileSizeHigh) << 32) | find.nFileSizeLow;
		InstallFile file;
		file.from = from;
		file.to = to;
		file.size = size;
		out.push_back(file);
		total += size;
	} while (FindNextFileW(handle, &find));

	FindClose(handle);
}

// Builds the list of files to copy. Returns false (with a user-facing message)
// when the payload that ships beside the installer is missing.
bool BuildInstallPlan(const UiStrings& strings)
{
	const std::string base = ExeDirectory();
	const std::string payload_exe = JoinPath(base, kPayloadExeName);
	const std::string payload_assets = JoinPath(base, kPayloadAssetsDir);

	if (!FileExists(payload_exe) || !DirectoryExists(payload_assets))
	{
		SetText("setup-error", strings.setup_error_payload);
		return false;
	}

	g_state.files.clear();
	g_state.next_file = 0;
	g_state.total_bytes = 0;
	g_state.done_bytes = 0;

	// Installing into the folder the installer already runs from would copy a
	// file onto itself; the payload is already there, so only finalise.
	if (!SameFolder(g_state.folder, base))
	{
		InstallFile launcher;
		launcher.from = payload_exe;
		launcher.to = JoinPath(g_state.folder, kPayloadExeName);
		launcher.size = FileSizeBytes(payload_exe);
		g_state.files.push_back(launcher);
		g_state.total_bytes += launcher.size;

		EnumerateFiles(payload_assets, JoinPath(g_state.folder, kPayloadAssetsDir),
			g_state.files, g_state.total_bytes);
	}

	return true;
}

// ---------------------------------------------------------------------------
// Progress UI
// ---------------------------------------------------------------------------
void UpdateProgressUI()
{
	const UiStrings& strings = SetupStrings();
	const int percent = g_state.total_bytes > 0
		? static_cast<int>((g_state.done_bytes * 100) / g_state.total_bytes)
		: 100;

	SetText("setup-progress-label", std::string(strings.setup_installing) + "  " + std::to_string(percent) + "%");

	if (g_document)
	{
		if (Rml::Element* fill = g_document->GetElementById("setup-progress-fill"))
			fill->SetProperty("width", std::to_string(percent) + "%");
	}
}

void ShowInstalling(bool on)
{
	if (!g_document)
		return;
	if (Rml::Element* overlay = g_document->GetElementById("setup-progress"))
		overlay->SetClass("hidden", !on);
}

// Writes the config, creates the shortcut and starts the installed launcher.
void FinalizeInstall()
{
	const std::string target = g_state.folder;
	const std::string data_dir = JoinPath(target, kPayloadAssetsDir);
	EnsureDirectory(data_dir);

	// A fresh config so the launcher boots with the chosen folder.
	const std::string config_path = JoinPath(data_dir, kConfigFileName);
	Config config;
	config.game_dir = target;
	config.Save(config_path);

	const std::string launcher = JoinPath(target, kPayloadExeName);
	if (FileExists(launcher))
	{
		if (g_state.shortcut)
			CreateDesktopShortcut(kShortcutName, launcher);

		ShellExecuteW(nullptr, L"open", ToWide(launcher).c_str(), nullptr,
			ToWide(target).c_str(), SW_SHOWNORMAL);
	}

	g_state.completed = true;
	g_state.installing = false;
	g_running = false;
}

// Copies a few files per call so the window keeps painting and animating.
void TickInstall()
{
	const auto start = std::chrono::steady_clock::now();

	while (g_state.next_file < g_state.files.size())
	{
		const InstallFile& file = g_state.files[g_state.next_file];
		EnsureDirectory(ParentDirectory(file.to));
		CopyFileW(ToWide(file.from).c_str(), ToWide(file.to).c_str(), FALSE);
		g_state.done_bytes += file.size;
		++g_state.next_file;

		const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - start).count();
		if (elapsed >= 10)
			break;
	}

	UpdateProgressUI();

	if (g_state.next_file >= g_state.files.size())
		FinalizeInstall();
}

void RefreshInfo(Rml::ElementDocument* document)
{
	SetText(document, "setup-path", g_state.folder);

	const long long free_bytes = FreeSpaceBytes(g_state.folder);
	SetText(document, "setup-space",
		free_bytes >= 0 ? SetupStrings().setup_free_prefix + FormatBytes(free_bytes) : std::string());
}

// ---------------------------------------------------------------------------
// Event handling: a single document-level listener, like App.
// ---------------------------------------------------------------------------
class SetupListener final : public Rml::EventListener
{
public:
	explicit SetupListener(Rml::ElementDocument* document) : document_(document) {}

	void ProcessEvent(Rml::Event& event) override
	{
		if (event.GetType() != "click")
			return;

		Rml::Element* element = event.GetTargetElement();
		while (element)
		{
			const std::string id = element->GetId();
			if (id == "setup-close" || id == "setup-quit")
			{
				g_running = false;
				return;
			}

			// While the copy runs the other controls are locked out.
			if (g_state.installing)
				return;

			if (id == "setup-browse")
			{
				OnBrowse();
				return;
			}
			if (id == "setup-shortcut")
			{
				g_state.shortcut = !g_state.shortcut;
				SyncShortcut(document_);
				return;
			}
			if (id == "setup-install")
			{
				OnInstall();
				return;
			}
			element = element->GetParentNode();
		}
	}

private:
	void OnBrowse()
	{
		std::string picked;
		if (PickFolder(SetupStrings().setup_folder_label, g_state.folder, picked))
		{
			g_state.folder = picked;
			SetText(document_, "setup-error", std::string());
			RefreshInfo(document_);
		}
	}

	void OnInstall()
	{
		const UiStrings& strings = SetupStrings();
		SetText(document_, "setup-error", std::string());

		// The folder must exist and be writable before we commit.
		if (g_state.folder.empty() || !EnsureDirectory(g_state.folder))
		{
			SetText(document_, "setup-error", strings.setup_error_path);
			return;
		}

		const std::string probe = JoinPath(g_state.folder, ".sel_probe.tmp");
		const bool writable = WriteTextFile(probe, "probe");
		if (writable)
			DeleteFileW(ToWide(probe).c_str());
		if (!writable)
		{
			SetText(document_, "setup-error", strings.setup_error_path);
			return;
		}

		const long long free_bytes = FreeSpaceBytes(g_state.folder);
		if (free_bytes >= 0 && free_bytes < kRequiredSpaceBytes)
		{
			SetText(document_, "setup-error", strings.setup_error_space);
			return;
		}

		if (!BuildInstallPlan(strings))
			return;

		g_state.installing = true;
		g_state.done_bytes = 0;
		ShowInstalling(true);
		UpdateProgressUI();
	}

	Rml::ElementDocument* document_ = nullptr;
};

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------
LRESULT CALLBACK SetupWindowProc(HWND hwnd, UINT message, WPARAM w_param, LPARAM l_param)
{
	switch (message)
	{
	case WM_NCHITTEST:
	{
		POINT point = { static_cast<short>(LOWORD(l_param)), static_cast<short>(HIWORD(l_param)) };
		ScreenToClient(hwnd, &point);

		RECT client = {};
		GetClientRect(hwnd, &client);

		// The top strip drags the window; the close button stays clickable.
		if (point.y >= 0 && point.y < kTopBarHeight && point.x < client.right - kCloseButtonWidth)
			return HTCAPTION;
		return DefWindowProcW(hwnd, message, w_param, l_param);
	}

	case WM_CLOSE:
		// Stop the loop; the teardown in RunPreLauncher destroys the window.
		g_running = false;
		return 0;

	default:
		break;
	}

	RmlWin32::WindowProcedure(g_context, hwnd, message, w_param, l_param);
	return DefWindowProcW(hwnd, message, w_param, l_param);
}

} // namespace

bool RunPreLauncher(SystemInterface_Win32& system_interface, RenderInterface_D3D11& render_interface)
{
	WNDCLASSEXW window_class = {};
	window_class.cbSize = sizeof(window_class);
	window_class.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
	window_class.lpfnWndProc = SetupWindowProc;
	window_class.hInstance = GetModuleHandleW(nullptr);
	window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
	window_class.hIcon = LoadIconW(window_class.hInstance, MAKEINTRESOURCEW(1));
	window_class.hIconSm = LoadIconW(window_class.hInstance, MAKEINTRESOURCEW(1));
	window_class.lpszClassName = kPreLauncherWindowClass;
	if (!RegisterClassExW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
	{
		MessageBoxW(nullptr, L"Could not register the installer window class.", L"Source Advanced Setup", MB_ICONERROR);
		return false;
	}

	const int screen_w = GetSystemMetrics(SM_CXSCREEN);
	const int screen_h = GetSystemMetrics(SM_CYSCREEN);

	g_window = CreateWindowExW(0, kPreLauncherWindowClass, L"Source Advanced Setup", WS_POPUP,
		(screen_w - kSetupWidth) / 2, (screen_h - kSetupHeight) / 2, kSetupWidth, kSetupHeight,
		nullptr, nullptr, window_class.hInstance, nullptr);
	if (!g_window)
	{
		MessageBoxW(nullptr, L"Could not create the installer window.", L"Source Advanced Setup", MB_ICONERROR);
		return false;
	}

	if (!render_interface.Initialise(g_window, kSetupWidth, kSetupHeight))
	{
		MessageBoxW(nullptr, L"Failed to initialise the installer renderer.", L"Source Advanced Setup", MB_ICONERROR);
		DestroyWindow(g_window);
		g_window = nullptr;
		return false;
	}

	system_interface.SetWindow(g_window);

	g_context = Rml::CreateContext("prelauncher", Rml::Vector2i(kSetupWidth, kSetupHeight));
	if (!g_context)
	{
		MessageBoxW(nullptr, L"Failed to create the installer UI context.", L"Source Advanced Setup", MB_ICONERROR);
	}
	else
	{
		g_document = g_context->LoadDocument(ExeDirectory() + "/SELauncher/ui/setup.rml");
		if (!g_document)
		{
			MessageBoxW(nullptr, L"Could not load the installer UI (SELauncher/ui/setup.rml).", L"Source Advanced Setup", MB_ICONERROR);
		}
	}

	if (g_document)
	{
		const UiStrings& strings = SetupStrings();
		SetText(g_document, "setup-title", strings.setup_title);
		SetText(g_document, "setup-heading", strings.setup_heading);
		SetText(g_document, "setup-sub", strings.setup_sub);
		SetText(g_document, "setup-folder-label", strings.setup_folder_label);
		SetText(g_document, "setup-browse", strings.setup_browse);
		SetText(g_document, "setup-install", strings.setup_install);
		SetText(g_document, "setup-quit", strings.setup_quit);
		SetText(g_document, "setup-shortcut-label", strings.setup_shortcut);
		SetText(g_document, "setup-download-note", strings.setup_download_note);
		SetText(g_document, "setup-progress-label", strings.setup_installing);

		SetupListener listener(g_document);
		g_document->AddEventListener("click", &listener, false);

		g_state = InstallState();
		g_state.folder = DefaultGameInstallDir();
		SyncShortcut(g_document);
		RefreshInfo(g_document);

		g_document->Show();
		g_document->Focus();

		ShowWindow(g_window, SW_SHOW);

		g_running = true;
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

			if (g_state.installing)
				TickInstall();
			if (!g_running)
				break;

			g_context->Update();
			render_interface.BeginFrame();
			g_context->Render();
			render_interface.PresentFrame();
		}
	}

	// -- Teardown ------------------------------------------------------------
	const bool completed = g_state.completed;

	g_document = nullptr;
	g_context = nullptr;
	Rml::RemoveContext("prelauncher");
	system_interface.SetWindow(nullptr);
	if (g_window)
	{
		DestroyWindow(g_window);
		g_window = nullptr;
	}

	return completed;
}

} // namespace se
