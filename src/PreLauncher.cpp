/*
 * PreLauncher.cpp
 *
 * See PreLauncher.h. A small frameless window (its own D3D11 render interface
 * and RmlUi context) that installs the launcher into a folder chosen by the
 * user, then starts it.
 */
#include "PreLauncher.h"

#include <windows.h>
#include <setupapi.h>
#include <shellapi.h> // ShellExecuteW

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <set>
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
#include "Assets.h"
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

// Names in the installed launcher layout.
constexpr const char* kPayloadExeName = "SELauncher.exe";
constexpr const char* kPayloadAssetsDir = "SELauncher";
constexpr const char* kConfigFileName = "launcher_config.json";
constexpr const char* kShortcutName = "Source Advanced";

HWND g_window = nullptr;
Rml::Context* g_context = nullptr;
Rml::ElementDocument* g_document = nullptr;
RenderInterface_D3D11* g_render_interface = nullptr;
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
	long long total_bytes = 0;
	long long done_bytes = 0;
	std::map<std::string, long long> file_sizes;
	bool extraction_started = false;
};

InstallState g_state;

void UpdateProgressUI();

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

std::string NormalizeRelativePath(std::string path)
{
	std::replace(path.begin(), path.end(), '\\', '/');
	while (path.compare(0, 2, "./") == 0)
		path.erase(0, 2);
	if (path.empty() || path.front() == '/' || path.find(':') != std::string::npos)
		return {};
	std::size_t begin = 0;
	while (begin <= path.size())
	{
		const std::size_t end = path.find('/', begin);
		const std::string part = path.substr(begin, end == std::string::npos ? end : end - begin);
		if (part.empty() || part == "." || part == "..")
			return {};
		if (end == std::string::npos)
			break;
		begin = end + 1;
	}
	std::transform(path.begin(), path.end(), path.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
	return path;
}

// The payload index is embedded beside the cabinet and defines every file the
// installer will accept. This keeps extraction bounded to the embedded build's
// own layout and gives the progress bar accurate byte totals.
bool BuildInstallPlan(const UiStrings& strings)
{
	std::vector<unsigned char> index;
	if (!ReadResource(GetModuleHandleW(nullptr), L"SELAUNCHER_PAYLOAD_INDEX", MAKEINTRESOURCEW(10), index))
	{
		SetText("setup-error", std::string(strings.setup_error_payload) + " (missing embedded file index)");
		return false;
	}

	g_state.files.clear();
	g_state.file_sizes.clear();
	g_state.total_bytes = 0;
	g_state.done_bytes = 0;
	g_state.extraction_started = false;
	std::string text(index.begin(), index.end());
	std::size_t line_start = 0;
	while (line_start < text.size())
	{
		const std::size_t line_end = text.find('\n', line_start);
		const std::string line = text.substr(line_start, line_end == std::string::npos ? line_end : line_end - line_start);
		line_start = line_end == std::string::npos ? text.size() : line_end + 1;
		if (line.empty())
			continue;
		const std::size_t separator = line.find('|');
		if (separator == std::string::npos)
			continue;
		const std::string source = line.substr(0, separator);
		const std::string key = NormalizeRelativePath(source);
		if (key.empty())
			continue;
		long long size = 0;
		try { size = std::stoll(line.substr(separator + 1)); }
		catch (...) { continue; }
		if (size < 0 || g_state.file_sizes.count(key) != 0)
			continue;
		g_state.file_sizes[key] = size;
		InstallFile file;
		file.from = source;
		file.to = JoinPath(g_state.folder, source);
		file.size = size;
		g_state.files.push_back(file);
		g_state.total_bytes += size;
	}
	if (g_state.files.empty())
	{
		SetText("setup-error", std::string(strings.setup_error_payload) + " (empty embedded file index)");
		return false;
	}
	return true;
}

struct CabinetContext
{
	InstallState* state = nullptr;
	DWORD error = ERROR_SUCCESS;
	std::set<std::string> selected;
	std::set<std::string> completed;
};

void RenderInstallFrame()
{
	if (!g_context || !g_render_interface)
		return;
	g_context->Update();
	g_render_interface->BeginFrame();
	g_context->Render();
	g_render_interface->PresentFrame();
}

UINT CALLBACK CabinetCallback(PVOID opaque, UINT notification, UINT_PTR param1, UINT_PTR)
{
	auto* context = static_cast<CabinetContext*>(opaque);
	if (!context || !context->state)
		return FILEOP_ABORT;

	if (notification == SPFILENOTIFY_FILEINCABINET)
	{
		auto* file = reinterpret_cast<FILE_IN_CABINET_INFO_W*>(param1);
		if (!file || !file->NameInCabinet)
			return FILEOP_ABORT;
		const std::string key = NormalizeRelativePath(ToUtf8(file->NameInCabinet));
		const auto expected = context->state->file_sizes.find(key);
		if (expected == context->state->file_sizes.end() || expected->second != file->FileSize)
		{
			context->error = ERROR_INVALID_DATA;
			return FILEOP_ABORT;
		}
		if (!context->selected.insert(key).second)
		{
			context->error = ERROR_INVALID_DATA;
			return FILEOP_ABORT;
		}

		const auto planned = std::find_if(context->state->files.begin(), context->state->files.end(),
			[&key](const InstallFile& item) { return NormalizeRelativePath(item.from) == key; });
		if (planned == context->state->files.end())
		{
			context->error = ERROR_INVALID_DATA;
			return FILEOP_ABORT;
		}
		if (!EnsureDirectory(ParentDirectory(planned->to)))
		{
			context->error = GetLastError() ? GetLastError() : ERROR_PATH_NOT_FOUND;
			return FILEOP_ABORT;
		}

		const std::wstring target = ToWide(planned->to);
		if (target.size() >= _countof(file->FullTargetName))
		{
			context->error = ERROR_FILENAME_EXCED_RANGE;
			return FILEOP_ABORT;
		}
		wcscpy_s(file->FullTargetName, target.c_str());
		return FILEOP_DOIT;
	}

	if (notification == SPFILENOTIFY_FILEEXTRACTED)
	{
		const auto* extracted = reinterpret_cast<const FILEPATHS_W*>(param1);
		if (!extracted || extracted->Win32Error != ERROR_SUCCESS)
		{
			context->error = extracted ? extracted->Win32Error : ERROR_INVALID_DATA;
			return FILEOP_ABORT;
		}
		const std::wstring target(extracted->Target ? extracted->Target : L"");
		const auto planned = std::find_if(context->state->files.begin(), context->state->files.end(),
			[&target](const InstallFile& item) { return _wcsicmp(ToWide(item.to).c_str(), target.c_str()) == 0; });
		if (planned == context->state->files.end())
		{
			context->error = ERROR_INVALID_DATA;
			return FILEOP_ABORT;
		}
		if (!context->completed.insert(NormalizeRelativePath(planned->from)).second)
		{
			context->error = ERROR_INVALID_DATA;
			return FILEOP_ABORT;
		}
		context->state->done_bytes += planned->size;
		UpdateProgressUI();
		RenderInstallFrame();
	}
	return NO_ERROR;
}

bool ExtractEmbeddedPayload(DWORD& out_error)
{
	out_error = ERROR_SUCCESS;
	std::vector<unsigned char> cabinet;
	if (!ReadResource(GetModuleHandleW(nullptr), L"SELAUNCHER_PAYLOAD", MAKEINTRESOURCEW(10), cabinet) ||
		cabinet.empty() || cabinet.size() > MAXDWORD)
	{
		out_error = ERROR_RESOURCE_DATA_NOT_FOUND;
		return false;
	}

	wchar_t temp_dir[MAX_PATH] = {};
	wchar_t cabinet_path[MAX_PATH] = {};
	const DWORD temp_length = GetTempPathW(_countof(temp_dir), temp_dir);
	if (temp_length == 0 || temp_length >= _countof(temp_dir) ||
		GetTempFileNameW(temp_dir, L"sel", 0, cabinet_path) == 0)
	{
		out_error = GetLastError();
		return false;
	}

	HANDLE output = CreateFileW(cabinet_path, GENERIC_WRITE, 0, nullptr, TRUNCATE_EXISTING,
		FILE_ATTRIBUTE_TEMPORARY, nullptr);
	if (output == INVALID_HANDLE_VALUE)
	{
		out_error = GetLastError();
		DeleteFileW(cabinet_path);
		return false;
	}
	DWORD written = 0;
	const bool written_ok = WriteFile(output, cabinet.data(), static_cast<DWORD>(cabinet.size()), &written, nullptr) &&
		written == cabinet.size();
	if (!written_ok)
		out_error = GetLastError() ? GetLastError() : ERROR_WRITE_FAULT;
	CloseHandle(output);
	if (!written_ok)
	{
		DeleteFileW(cabinet_path);
		return false;
	}

	CabinetContext context;
	context.state = &g_state;
	const BOOL extracted = SetupIterateCabinetW(cabinet_path, 0, CabinetCallback, &context);
	if (!extracted && context.error == ERROR_SUCCESS)
		context.error = GetLastError() ? GetLastError() : ERROR_INSTALL_FAILURE;
	if (extracted && context.error == ERROR_SUCCESS &&
		(context.completed.size() != context.state->files.size() ||
			context.state->done_bytes != context.state->total_bytes))
		context.error = ERROR_INVALID_DATA;
	DeleteFileW(cabinet_path);
	out_error = context.error;
	return extracted != FALSE && context.error == ERROR_SUCCESS;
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

// Extracts the embedded cabinet after the setup window enters its progress
// state. SetupAPI reports each completed file to the progress UI.
void TickInstall()
{
	if (g_state.extraction_started)
		return;
	g_state.extraction_started = true;
	DWORD error = ERROR_SUCCESS;
	if (!ExtractEmbeddedPayload(error))
	{
		g_state.installing = false;
		ShowInstalling(false);
		SetText("setup-error", std::string(SetupStrings().setup_error_payload) + " (Windows error " + std::to_string(error) + ")");
		return;
	}
	g_state.done_bytes = g_state.total_bytes;
	UpdateProgressUI();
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

		if (!BuildInstallPlan(strings))
			return;
		// Reserve the expanded launcher payload plus extraction headroom. The
		// installer does not need the game's later 2 GB download at this stage.
		const long long required = g_state.total_bytes + 32LL * 1024 * 1024;
		const long long free_bytes = FreeSpaceBytes(g_state.folder);
		if (free_bytes >= 0 && free_bytes < required)
		{
			SetText(document_, "setup-error", strings.setup_error_space);
			return;
		}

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
	g_render_interface = &render_interface;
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
		g_document = g_context->LoadDocument("ui/setup.rml");
		if (!g_document)
		{
			MessageBoxW(nullptr, L"Could not load the embedded installer UI.", L"Source Advanced Setup", MB_ICONERROR);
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
