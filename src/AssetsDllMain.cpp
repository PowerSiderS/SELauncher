#include <windows.h>

// SELauncherAssets.dll is a resource container. It needs no initialization,
// but a minimal entry point lets MSVC link it as a normal loadable DLL.
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID)
{
	return TRUE;
}
