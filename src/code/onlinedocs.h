#pragma once
#include <string>

// The full documentation (every C++ hook topic, every opcode with all its encoded forms) is not built
// into x90: it lives on the x90 site (GitHub Pages, built from docs/src by docs/build.py) and is
// downloaded the first time the Opcodes or C++ Hooks guide window opens, then kept in
// %APPDATA%\x90\docs so it also works offline. Until it is there, the small built-in reference is used.
namespace OnlineDocs
{
// Where the site lives. Pages are kSite + "#/opcodes/<id>"; data files are kSite + "data/<file>".
inline constexpr const char* kSite = "https://unblonded.github.io/x90/";

enum class State
{
    Idle,        // nothing started yet
    Working,     // loading the cache and / or downloading
    Ready,       // downloaded or cached docs are in use
    Offline,     // no cache and the site couldn't be reached: built-in docs in use
};

// Starts loading the cache and checking the site for a newer version, on a background thread.
// Does nothing while a check is running; after the first call only `force` checks again.
void Start(bool force = false);

// Call once per frame on the UI thread, before anything reads HookDocs() / OpcodeReference().
// Returns true when a new set of docs was just swapped in (indices into the old lists are stale).
bool Poll();

State GetState();
std::string Status();    // one line for the docs windows: "Full docs v4 (downloaded 2026-12-04)"
int Version();           // docs version in use, 0 for the built-in ones

// Opens kSite at `route` ("opcodes/mov", "hooks/ctx-skip", "" for the start page) in the browser.
void OpenInBrowser(const std::string& route);
}
