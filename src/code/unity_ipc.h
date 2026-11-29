#pragma once
// Shared memory between x90 and unity_agent.dll (injected into a Unity game). The host fills in
// `outPath` and bumps `request`; the agent dumps every class through the game's own runtime API
// (IL2CPP or Mono) into that file and reports through `status`.
//
// Dump file, UTF-8, one record per line, fields separated by '|':
//   R|il2cpp or R|mono                                  runtime
//   A|<assembly/image name>
//   C|<namespace>|<name>|<parent full name>|<flags>|<class ptr hex>|<instance size>
//        flags: 1 value type, 2 enum, 4 interface, 8 abstract
//   F|<name>|<type name>|<offset>|<attrs>|<kind>|<value size>
//        attrs: field attributes (0x10 static, 0x40 literal); kind: r reference, v value type, e enum
//        (then <type name> is the underlying type); value size: bytes for v/e, else 0
//   M|<name>|<return type>|<param count>|<native address hex>|<method flags>
//   E|<error text>                                       a class that could not be read
#include <cstdint>
#include <cwchar>

namespace unityipc
{
constexpr uint32_t kMagic = 0x41393055; // 'U09A'
enum Status : uint32_t { kIdle = 0, kRunning = 1, kDone = 2, kError = 3 };
enum Runtime : uint32_t { kNone = 0, kIl2cpp = 1, kMono = 2 };

struct Block
{
    uint32_t magic;
    volatile uint32_t request;   // host bumps to ask for a dump
    volatile uint32_t handled;   // agent copies request here when it starts that dump
    volatile uint32_t status;
    volatile uint32_t runtime;
    volatile uint32_t progress;  // classes written
    volatile uint32_t total;     // classes to write (0 = unknown yet)
    volatile uint32_t cancel;    // host sets 1 to abandon the dump in progress
    volatile uint32_t stop;      // host sets 1 to retire the agent's worker
    wchar_t outPath[520];
    char message[512];
};

inline void MappingName(uint32_t pid, wchar_t* out, size_t count)
{
    swprintf(out, count, L"Local\\x90_unity1_%u", pid);
}
} // namespace unityipc
