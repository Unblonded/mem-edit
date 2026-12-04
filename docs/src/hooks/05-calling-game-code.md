---
category: Calling game code
blurb: Calling the game's own functions, and the original version of a function you have hooked.
---

## Fn<Signature>(address)
keywords: call function game invoke function pointer signature typedef
summary: Calls a function in the game.
see: Original("address"), Calling convention (Windows x64), ctx.Arg<T>(i)

### Syntax
```cpp
template <class Sig> Sig* Fn(uint64_t address);

Fn<int(uint64_t, int)>(addr)(player, 100);
using AddGold = void(uint64_t self, int amount);
Fn<AddGold>(Module("game.exe") + 0x55A0)(player, 500);
```

### Details
Give the signature as a C++ function type: return type, then argument types. 64-bit Windows has a single calling convention, so no `__stdcall` / `__fastcall` is needed, and member functions are ordinary functions whose first argument is `this`.

```text
game's type                    write it as
Player* / any pointer          uint64_t (or the pointer type)
int, unsigned, enum            int / uint32_t
bool                           bool
float / double                 float / double   (passed in xmm registers)
const char* / const wchar_t*   the same
small struct (<= 8 bytes)      the struct, by value
larger struct                  a pointer to it
```

**From a HOOK** the call runs on the game thread, in the middle of whatever the game was doing: usually what game functions expect. **From OnRun** it runs on x90's worker thread inside the game: fine for simple functions (add gold, set a value), risky for anything that touches rendering, physics or the game's per-thread state. To call a function "from the game thread" on demand, set a flag in OnRun or a GUI Button and make the call in a HOOK that runs every frame.

### Example
```cpp
// void Player::AddGold(int amount) at game.exe+55A0
uint64_t g_player;
HOOK("game.exe+4A2C0") { g_player = ctx.rcx; }   // capture the player

void OnRun(const char* args) {
    if (g_player) Fn<void(uint64_t, int)>(Module("game.exe") + 0x55A0)(g_player, atoi(args));
}
```

### Notes
A wrong signature (too few arguments, float vs int) passes garbage and can crash the game later, which no guard can undo. If the function is HOOKed, calling it runs your HOOK too: use [[Original("address")]] to call the unhooked version.

## Original("address")
keywords: original trampoline call original wrap function result passthrough
summary: The HOOKed function without your hook, to call from your code.
see: Fn<Signature>(address), ctx.Return(), Detours and trampolines

### Syntax
```cpp
uint64_t Original(const char* hookAddress);
```

### Details
Pass **exactly the text** of the HOOK (the same string, character for character). You get the address of its *trampoline*: a copy of the instructions the detour replaced (relocated so they still work at their new address), followed by a jump back into the function right after them. Calling it with `Fn` runs the real function, unhooked, and gives you its result, which you can then change and `Return`.

Returns 0 if no applied HOOK in this build has that text.

This is the classic *wrap* pattern: call the original, adjust its result, return that.

### Example
```cpp
// int GetDamage(Weapon* w, int level)
HOOK("game.exe+6100") {
    auto real = Fn<int(uint64_t, int)>(Original("game.exe+6100"));
    int dmg = real(ctx.rcx, (int)ctx.rdx);
    ctx.Return(dmg * 3);
}
```

### Notes
Only meaningful for a HOOK at a function's **first instruction**: mid-function, the trampoline continues the function from the middle, which isn't a callable function.
