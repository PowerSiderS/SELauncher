/*
 * PreLauncher.h
 *
 * The standalone installer ("pre-launcher"). Unlike the main launcher it is a
 * separate program whose only job is to set the game folder: it asks the user
 * where the game should live, copies SELauncher.exe and the SELauncher/ assets
 * from the folder it was shipped in into that location, writes the config and
 * (optionally) drops a "Source Advanced" desktop shortcut, then starts the
 * freshly installed launcher.
 *
 * Distribution layout (all three sit in the same folder):
 *   PreLauncher.exe
 *   SELauncher.exe          <- installed into the chosen folder
 *   SELauncher/             <- installed into the chosen folder
 */
#pragma once

class SystemInterface_Win32;
class RenderInterface_D3D11;

namespace se {

// Window class used by the installer window, so a repeated launch can find and
// focus it while setup is still on screen.
inline constexpr const wchar_t* kPreLauncherWindowClass = L"SELauncherSetupWindowClass";

// Runs the installer window to completion. Returns true when the install
// finished (launcher copied, config written and the launcher started); false
// when the user quit or the install could not run.
bool RunPreLauncher(SystemInterface_Win32& system_interface, RenderInterface_D3D11& render_interface);

} // namespace se
