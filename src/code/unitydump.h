#pragma once
// Unity class dumper: injects unity_agent.dll (embedded in x90.exe) into a Unity game, which lists
// every class through the game's own IL2CPP or Mono API, then parses the result. Also finds live
// instances of a class by scanning the heap for its object header.
#include "core/target.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct UnityField
{
    std::string name, type;  // type: C# name ("System.Int32", "UnityEngine.Vector3"); enums: underlying type
    uint32_t offset = 0;     // from the object's start (value types: from the struct's start, header removed)
    uint32_t attrs = 0;      // FieldAttributes (0x10 static, 0x40 const)
    char kind = 'r';         // r reference / primitive, v value type, e enum
    int valueSize = 0;       // bytes, for v / e
    bool IsStatic() const { return (attrs & 0x10) != 0; }
    bool IsConst() const { return (attrs & 0x40) != 0; }
};

struct UnityMethod
{
    std::string name, ret;
    uint32_t params = 0;
    uint64_t address = 0;    // native code (IL2CPP only; 0 if not compiled / abstract)
    uint32_t flags = 0;      // MethodAttributes (0x10 static, 0x40 virtual, 0x400 abstract)
};

struct UnityClass
{
    std::string ns, name, parent, assembly;
    uint32_t flags = 0;      // 1 value type, 2 enum, 4 interface, 8 abstract
    uint64_t klass = 0;      // Il2CppClass* / MonoClass* in the target
    int size = 0;            // instance size including the object header
    std::vector<UnityField> fields;
    std::vector<UnityMethod> methods;
    std::string FullName() const { return ns.empty() ? name : ns + "." + name; }
};

struct UnityDump
{
    std::string runtime;     // "il2cpp" / "mono"
    std::vector<UnityClass> classes;
    std::vector<std::string> errors;
    std::string file;        // the raw dump on disk
};

// "IL2CPP", "Mono" or "" from the target's loaded modules.
std::string DetectUnityRuntime(const Process& proc);

// Lays a field out as dissector fields (Vector3 becomes .x .y .z). Returns false for types it can't
// place, which are left for the dissector to guess.
struct StructField;
bool UnityFieldToStruct(const UnityField& f, bool is64, std::vector<StructField>& out);
// The instance layout of `c` (non-static fields, header named) for the dissector, sorted by offset.
std::vector<StructField> UnityClassLayout(const UnityClass& c, bool is64);

class UnityDumper
{
public:
    enum class State { Idle, Working, Done, Failed };

    ~UnityDumper();
    // Starts a dump of `pid` on a worker thread (injects the agent on first use).
    void Start(DWORD pid);
    void Cancel();
    State GetState() const { return m_state; }
    // Classes written so far / total (0 = not known yet).
    void Progress(uint32_t& done, uint32_t& total) const;
    std::string Status() const;
    std::shared_ptr<const UnityDump> Result() const;
    // The target went away: drop the connection (the agent stays loaded in a live target).
    void Reset();

    // Live objects whose header points at `klass` (IL2CPP: the class; Mono: a vtable of the class).
    // Blocking; runs over the target's private read-write memory. Stops after `max`.
    static std::vector<uint64_t> FindInstances(const Process& proc, const UnityDump& dump, uint64_t klass,
                                               size_t max, std::atomic<bool>* cancel = nullptr);

private:
    void Run(DWORD pid);
    bool Connect(DWORD pid, std::string& error);
    void Disconnect();
    void SetStatus(const std::string& s);

    std::thread m_worker;
    std::atomic<State> m_state{ State::Idle };
    std::atomic<bool> m_cancel{ false };
    mutable std::mutex m_mutex;
    std::string m_status;
    std::shared_ptr<const UnityDump> m_result;
    void* m_process = nullptr;
    void* m_mapping = nullptr;
    void* m_block = nullptr;
    DWORD m_pid = 0;
};
