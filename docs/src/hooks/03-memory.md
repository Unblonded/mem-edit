---
category: Memory
blurb: Reading and writing game memory from your code: Mem, Read/Write, pointer chains, modules and AOB scans.
---

## Mem<T>(address)
keywords: memory read write variable reference int float double ref
summary: Game memory used like a variable.
see: Read<T> / Write<T>, Types, Ptr(base, offsets...)

### Syntax
```cpp
template <class T> Ref<T> Mem(uint64_t address);
template <class T, class P> Ref<T> Mem(P* pointer);

Mem<int>(a) = 5;     Mem<int>(a) += 5;     int v = Mem<int>(a);
```

### Details
`Mem<T>` returns a `Ref<T>`: a tiny object that **reads** when you use it as a value and **writes** when you assign to it. Every operator you'd use on a variable works:

```text
=  +=  -=  *=  /=  |=  &=  ^=  ++  --   (prefix and postfix)
```

For anything else (`%`, shifts, min/max) read, compute and assign: `hp = std::min<int>(hp, 999);`. A compound assignment is a read followed by a write, not one atomic operation: if the game's own threads write the same value at the same moment, use `InterlockedAdd((volatile LONG*)addr, n)` instead.

`T` is the type stored there. The instruction you hooked tells you:

```text
byte ptr     uint8_t, int8_t, bool
word ptr     int16_t, uint16_t
dword ptr    int, uint32_t, float      (movss / addss mean float)
qword ptr    int64_t, uint64_t, double, pointers   (movsd / addsd mean double)
```

**A bad address never crashes**: a read gives `T{}` (0) and a write does nothing. Each access is a guarded copy, so a null or freed pointer just reads as 0. Writing to read-only memory (code, constant data) temporarily unprotects the page for the write.

Pass a `Mem` straight to `Print` or `Watch`: it is turned into its value.

### Example
```cpp
HOOK("game.exe+1A2B30") {
    auto hp    = Mem<int>(ctx.rbx + 0x18);
    auto maxHp = Mem<int>(ctx.rbx + 0x1C);
    if (hp < maxHp / 2) hp = maxHp;   // refill below half
}
```

### Notes
`auto x = Mem<int>(a)` keeps a *reference*: it re-reads every time you use `x`. `int x = Mem<int>(a)` takes a copy of the value now. Prefer the copy when you read a value several times and don't expect it to change in between.

## Read<T> / Write<T>
keywords: read write memory safe function struct copy
summary: The same as Mem, as plain functions.
see: Mem<T>(address), Pointers and strings

### Syntax
```cpp
template <class T> T Read(uint64_t address);
template <class T> bool Write(uint64_t address, T value);
```

### Details
`Read` returns `T{}` (zeroes) if the address can't be read. `Write` returns `false` if it can't be written, after trying to unprotect the page (code and read-only data become writable for that one write, then their protection is put back).

`T` can be any plain type: numbers, structs of numbers, `std::array<char, 32>` for a fixed string. Define a struct with the game's layout to read several fields in one go:

```cpp
#pragma pack(push, 1)        // only if the game's struct really has no padding
struct Stats { int hp, maxHp; float speed; uint8_t level; };
#pragma pack(pop)
Stats s = Read<Stats>(player + 0x18);
```

### Example
```cpp
struct Vec3 { float x, y, z; };
HOOK("game.exe+3C10") {
    Vec3 pos = Read<Vec3>(ctx.rcx + 0x80);
    pos.z += 10;   // up
    Write<Vec3>(ctx.rcx + 0x80, pos);
}
```

### Notes
A struct read is one copy: either all of it is read or (if any byte is unreadable) you get zeroes.

## Ptr(base, offsets...)
keywords: pointer chain path multilevel follow dereference pointer scan
summary: Follows a pointer chain: Ptr(b, 0x10, 0x138) is [[b]+0x10]+0x138.
see: Module("name"), Mem<T>(address), Address expressions

### Syntax
```cpp
uint64_t Ptr(uint64_t base, int64_t offset, ...);
```

### Details
Each step reads the 8-byte pointer at the current address and adds the next offset:

```text
Ptr(b, o1)           [b] + o1
Ptr(b, o1, o2)       [[b] + o1] + o2
Ptr(b, o1, o2, o3)   [[[b] + o1] + o2] + o3
```

The result is the **final address**, not the value there: wrap it in `Mem<T>` to use it. If any link in the chain is 0 (null), or can't be read, `Ptr` returns 0, and `Mem<T>(0)` safely reads 0, so a chain that isn't set up yet (a menu, a loading screen) is harmless.

x90's address-list path `[[game.exe+5F00]+10]+8` is `Ptr(Module("game.exe") + 0x5F00, 0x10, 0x8)`. A pointer-scan result `game.exe+5F00 -> 10 -> 8` is the same thing.

### Example
```cpp
void OnRun(const char*) {
    uint64_t gold = Ptr(Module("game.exe") + 0x5F00, 0x8, 0x20);
    if (!gold) { Print("not in game yet\n"); return; }
    Mem<int>(gold) = 99999;
}
```

### Notes
Ptr follows the chain every time you call it. Inside a HOOK the object is usually already in a register (`ctx.rcx`), which is faster and always current.

## Module("name")
keywords: module base address dll exe image aslr
summary: A module's base address, so you can write module+offset in code.
see: Ptr(base, offsets...), Address expressions

### Syntax
```cpp
uint64_t Module(const char* name = nullptr);
```

### Details
`Module("game.exe")` is where game.exe is loaded in this run (Windows moves it every launch: ASLR). `Module()` with no name is the game's own .exe. Returns 0 if that module isn't loaded. Names are case-insensitive and are the file name only (`"UnityPlayer.dll"`, not a path).

`game.exe+1A2B30` in x90 is `Module("game.exe") + 0x1A2B30` in code.

### Example
```cpp
void OnRun(const char*) {
    Print("game.exe is at %p, UnityPlayer.dll at %p\n",
          (void*)Module("game.exe"), (void*)Module("UnityPlayer.dll"));
}
```

### Notes
It is `GetModuleHandleA` underneath: cheap, but cache it in a static if you call it on every hit.

## Aob("pattern")
keywords: aob scan signature pattern bytes search find wildcard rel32 sig aoball
summary: Searches the game's memory for a byte pattern, from your code.
see: AOB hooks (aob:module:pattern), Rel32(address), RIP-relative addressing

### Syntax
```cpp
uint64_t Aob(const char* pattern, const char* module = nullptr);
std::vector<uint64_t> AobAll(const char* pattern, const char* module = nullptr, size_t limit = 1000);
```

### Details
The same patterns as the AOB Scan window:

```text
48 8B 05     exact bytes (spaces and commas optional)
?? or ?      any byte
4? / ?8      one nibble fixed, the other any
|            where the result points (otherwise the first byte)
```

Where it searches:

```text
module = "game.exe"   that module's whole image (code and data)
module = nullptr      the game's .exe
module = "*"          all of the game's committed, readable memory (slow: seconds)
```

`Aob` returns the first match or 0; `AobAll` every match in address order, at most `limit`. Your own DLL and the calling thread's stack are never searched (the pattern you pass sits there). A pattern that isn't valid hex prints `[Aob("..."): that isn't a pattern ...]` once.

Searching takes milliseconds for a module and much longer for `"*"`: do it once (in `OnRun`, `OnEnable`, or behind a `static`) and keep the result, never on every hit.

### Example
```cpp
void OnEnable() {
    // all the places that subtract ammo:  dec dword ptr [rbx+24]
    for (uint64_t a : AobAll("FF 4B 24", "game.exe"))
        Print("dec ammo at game.exe+%llX\n", a - Module("game.exe"));
}
```

### Notes
To hook the place a pattern finds, put it in the HOOK itself: `HOOK("aob:game.exe:...")`. x90 needs a HOOK's address before your code runs, so a HOOK can't use `Aob()`.

## Rel32(address)
keywords: rel32 relative offset rip call jmp global variable follow
summary: Follows the 4-byte relative offset at an address: where a call goes or which global an instruction uses.
see: Aob("pattern"), RIP-relative addressing, Relative jump maths

### Syntax
```cpp
uint64_t Rel32(uint64_t address);   // address + 4 + (int32_t)[address]
```

### Details
x64 code refers to functions and globals by a signed 32-bit offset from the **end of the instruction**. `Rel32(a)` reads the `int32` at `a` and returns `a + 4 + offset`, which is the target **when the offset is the last 4 bytes of the instruction**:

```text
E8 xx xx xx xx            call rel32              Rel32(at the xx)  -> the function
E9 xx xx xx xx            jmp rel32               -> the jump target
48 8B 05 xx xx xx xx      mov rax, [rip+X]        -> the global it reads
8B 0D xx xx xx xx         mov ecx, [rip+X]        -> the global
48 8D 0D xx xx xx xx      lea rcx, [rip+X]        -> the address it loads
```

Put the `|` of the pattern on the first byte of the offset. Returns 0 if the address is 0.

When an **immediate follows** the offset (`C7 05 xx xx xx xx 01 00 00 00` is `mov dword ptr [rip+X], 1`), the instruction ends 4 bytes later than Rel32 assumes: add the immediate's size yourself, `Rel32(a) + 4`.

### Example
```cpp
uint64_t g_health;   // the global that "mov eax, [rip+X]" reads
void OnRun(const char*) {
    g_health = Rel32(Aob("8B 05 | ?? ?? ?? ?? 85 C0 7E 1F", "game.exe"));
    Print("health at %p = %d\n", (void*)g_health, Read<int>(g_health));
}
```

## Pointers and strings
keywords: string char text name raw pointer cast direct wide utf16 wchar
summary: Your code is inside the game: its pointers are your pointers.
see: Exceptions in your code, Print(format, ...)

### Details
`Mem` / `Read` / `Write` are the safe way in, but a plain C++ pointer works too: your DLL shares the game's address space.

```cpp
const char* name = (const char*)(ctx.rcx + 0x10);   // char name[32] inline in the object
const char* name2 = Read<const char*>(ctx.rcx + 0x10); // a char* field: read the pointer first
float* pos = (float*)(ctx.rcx + 0x80);
pos[2] += 10;
```

Raw pointers **do crash** on a bad address. Inside a HOOK, OnRun or your threads that is caught and reported (see [[Exceptions in your code]]), and the hit's register changes are undone, but prefer `Read` for anything that may be null.

Strings:

```text
%s  / %.32s       char strings (precision for fixed buffers that may not end in 0)
%ls / %.32ls      wchar_t (UTF-16) strings, as used by Windows and Unreal (FString)
std::string(p, strnlen(p, 64))   a safe copy of at most 64 chars
```

### Example
```cpp
HOOK("game.exe+4A2C0") {
    const char* name = (const char*)(ctx.rcx + 0x10);
    static int n;
    if (n++ % 50 == 0) Print("%.32s\n", name);
}
```

### Notes
Never keep a pointer into the game's *temporary* objects (a damage event, a string being built) past the hit: the game frees them. Copy what you need.
