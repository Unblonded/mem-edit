#include <windows.h>

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hModule);
        MessageBoxA(nullptr, "Hello from injected DLL!", "Test DLL", MB_OK | MB_ICONINFORMATION);
    }
    return TRUE;
}
