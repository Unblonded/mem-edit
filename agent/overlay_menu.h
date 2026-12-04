#pragma once
// The in-game Script GUI menu of overlay_agent.dll: an interactive window over the game showing the C++
// scripts' widgets (see overlay_ipc.h). Runs on its own thread with its own Direct3D 11 device and Dear
// ImGui, so it doesn't depend on how the game renders.
#include <windows.h>

namespace overlayipc { struct Block; }

namespace menu
{
// Starts the menu thread. It stays idle (no window, no device) until x90 turns the menu on.
// gameWindow: the agent's pick of the game's main window.
void Start(overlayipc::Block* block, HMODULE self, HWND (*gameWindow)());
// Closes the menu and ends its thread. False if the thread didn't finish in time (then nothing it uses
// may be freed, and the DLL must stay loaded).
bool Stop();
// The menu's own swap chain, so the frame counter can leave its presents out.
bool IsOwnSwapChain(const void* swapChain);
} // namespace menu
