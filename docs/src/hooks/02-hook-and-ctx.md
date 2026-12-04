---
category: HOOK and ctx
blurb: The HOOK macro, the register context it hands you, and the three ways a hit can end.
---

## HOOK("address")
keywords: hook macro address expression site detour block
summary: Runs the block every time the game reaches that instruction, just before it runs.
see: Address expressions, AOB hooks (aob:module:pattern), ctx registers, What happens at a hooked instruction

### Syntax
```cpp
HOOK("game.exe+1A2B30") { ... }
HOOK("[[game.exe+5F00]+10]+8") { ... }
HOOK("aob:game.exe:48 8B 05 ?? ?? ?? ?? | 89 41 10") { ... }
```

### Details
`HOOK` declares a function `void (memhook::Context& ctx)` and registers it under the address text. The block runs **before** the hooked instruction, on the game thread that reached it, every single time.

The address is any [[Address expressions|address expression]], resolved once when you press F5, or an [[AOB hooks (aob:module:pattern)|AOB pattern]] that finds the instruction by its bytes.

Inside the block:

```text
ctx.rax ... ctx.r15      the general registers (rsp read-only)
ctx.xmm[0..15]           the SSE registers (.f float, .d double)
ctx.rflags               the flags
ctx.Skip()               don't run the hooked instruction
ctx.Return(v)            return v from the function (first instruction only)
ctx.Arg<T>(i)            argument i (first instruction only)
return;                  just end your block: the game carries on normally
```

Anything you change in `ctx` is what the game sees when it continues.

### Rules
x90 finds HOOKs by **reading the source text**, before compiling. So:

- the address must be a plain string literal: `HOOK("game.exe+10")`, not `HOOK(name)` or `HOOK("game.exe+" "10")`;
- each address text once per script, and no two HOOKs on the same resolved address;
- at most **16** HOOKs per script (use more tabs or cheat-table scripts for more);
- the text must be shorter than 512 characters;
- HOOKs in `//` or `/* */` comments are ignored.

A HOOK the compiler sees but x90 didn't (built by a macro, for instance) prints `[HOOK("...") on line N is not hooked: write its address as a plain string literal.]`.

### Example
```cpp
// add dword ptr [rax], 0x19   (+25 gold per pickup)
HOOK("game.exe+1A2B30") {
    Mem<int>(ctx.rax) += 500;   // +500 instead...
    ctx.Skip();                 // ...and not the original +25
}
```

### Notes
The block runs on the game's thread, so the game waits for it: keep it short (see [[Threads and speed]]). Several threads can be inside the same HOOK at once.

## AOB hooks (aob:module:pattern)
keywords: aob signature pattern bytes hook survive update wildcard pipe
summary: Find the instruction to hook by its bytes, so the HOOK survives game updates.
see: HOOK("address"), Aob("pattern"), Find a function's start

### Syntax
```cpp
HOOK("aob:game.exe:29 43 18 8B 43 18")          // hook the first byte of the match
HOOK("aob:game.exe:48 8B 05 ?? ?? ?? ?? | 89 41 10")   // hook where the | is
HOOK("aob:29 43 18 | 8B 43 18")                 // no module: all executable memory
```

### Details
After `aob:` comes an optional module name and a colon, then the pattern:

```text
8B         an exact byte
?? or ?    any byte
4?  ?8     a byte with only one nibble fixed
|          where the hooked instruction starts (default: the first byte)
```

Spaces between bytes are optional but make it readable. With a module, only that module's image is searched; without one, all of the game's executable memory (slower, and more likely to find a second copy).

The pattern must match **exactly one** place. The search runs on F5; its result is remembered until you edit the pattern or the game restarts. Once the instruction is hooked its bytes are partly a jump, so x90 keeps the remembered address rather than searching again.

Errors (shown on the HOOK's row and in the output):

```text
the pattern isn't in game.exe (the game changed? AOB Scan > Find similar)
the pattern matches more than one place in game.exe: make it longer
no module named "x.dll" is loaded
bad pattern: ...
```

The `|` must land on the **start of an instruction**: hooking the middle of one corrupts it.

### Example
```cpp
// sub [rbx+18], eax ; mov eax, [rbx+18]   - the | picks the mov
HOOK("aob:game.exe:29 43 18 | 8B 43 18") {
    Watch("hp", (int)Mem<int>(ctx.rbx + 0x18));
}
```

### Tip
Right-click an instruction > *Detour this function* > *Hook with C++ here, found by AOB* makes a pattern that is unique in the game right now and writes the HOOK with it. If no unique pattern can be made, it falls back to a plain address (and says so in the log).

## ctx registers
keywords: rax rbx rcx rdx rsi rdi rbp rsp r8 r9 r10 r11 r12 r13 r14 r15 context regs eax ax al
summary: The general-purpose registers at the hook, readable and writable.
see: Context layout, ctx.xmm[], ctx.rflags

### Syntax
```cpp
uint64_t rax, rcx, rdx, rbx;
uint64_t rsp;                // read-only
uint64_t rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15;
uint64_t rflags;
```

### Details
Every register is 64 bits. The 32/16/8-bit names you see in the disassembly are parts of them:

```text
64-bit  32-bit  16-bit  8-bit low  8-bit high
rax     eax     ax      al         ah
rcx     ecx     cx      cl         ch
rdx     edx     dx      dl         dh
rbx     ebx     bx      bl         bh
rsi     esi     si      sil
rdi     edi     di      dil
rbp     ebp     bp      bpl
r8      r8d     r8w     r8b        (same for r9-r15)
```

Reading a part is a cast or a shift; writing one is a mask:

```cpp
(int)ctx.rax                 // eax as a signed int
(uint32_t)ctx.rax            // eax unsigned
(int16_t)ctx.rax             // ax
(uint8_t)ctx.rax             // al
(uint8_t)(ctx.rax >> 8)      // ah
ctx.rax = (uint32_t)v;       // set eax: like the CPU, clears the top 32 bits
ctx.rax = (ctx.rax & ~0xFFFFull) | (uint16_t)v;   // set only ax
ctx.rax = (ctx.rax & ~0xFFull) | (uint8_t)v;      // set only al
```

A register that holds an address (`[rcx+0x24]` in an instruction) is used with Mem: `Mem<int>(ctx.rcx + 0x24)`.

`rsp` is **read-only**: the thunk returns through its own frame and restores `rsp` from it, so changes are discarded. Read the stack with `Read<T>(ctx.rsp + n)`; write it with `Write<T>(ctx.rsp + n, v)` if you really mean to.

### Example
```cpp
// mov dword ptr [rbx+0x18], eax   (eax = the new hp)
HOOK("game.exe+1A2B30") {
    int newHp = (int)ctx.rax;
    if (newHp < 50) ctx.rax = 50;   // never below 50
}
```

### Notes
`ctx.rax = -1` sign-extends to `0xFFFFFFFFFFFFFFFF`, which is what a 64-bit `-1` is. For a 32-bit value write `ctx.rax = (uint32_t)-1` (`0x00000000FFFFFFFF`), matching what `mov eax, -1` would leave.

## ctx.xmm[]
keywords: xmm float double sse vector registers xmm0 xmm1 lanes packed
summary: The SSE registers xmm0-15, where floats and doubles live.
see: movss, addss / addsd, ctx.Arg<T>(i), Change a float

### Syntax
```cpp
union Xmm {
    float f;         // the low float          (ss instructions)
    double d;        // the low double         (sd instructions)
    uint64_t u;      // the low 64 bits, raw
    float fs[4];     // all four floats        (ps instructions)
    double ds[2];    // both doubles           (pd instructions)
    uint8_t bytes[16];
};
Xmm xmm[16];
```

### Details
Games keep floating-point values in xmm registers. `movss xmm0, [rax+0x20]` loads a float into the low lane of xmm0; `addss xmm1, xmm0` adds floats; `cvtss2sd` converts float to double; `cvttss2si eax, xmm0` truncates to an int.

```text
ss  scalar single  one float in lane 0           ctx.xmm[n].f
sd  scalar double  one double in lane 0          ctx.xmm[n].d
ps  packed single  four floats                   ctx.xmm[n].fs[0..3]
pd  packed double  two doubles                   ctx.xmm[n].ds[0..1]
```

A `Vector3` loaded with `movups` sits in `fs[0]`, `fs[1]`, `fs[2]`.

All 16 are saved and loaded back in full (all 128 bits), so changes to any lane reach the game.

### Example
```cpp
// mulss xmm0, dword ptr [rcx+0x40]   (speed * multiplier)
HOOK("game.exe+3C10") {
    Watch("speed in", ctx.xmm[0].f);
    ctx.xmm[0].f *= 2.0f;
}
```

### Notes
The upper halves of the ymm registers (AVX) are not saved. Your code is compiled without AVX, so it doesn't touch them either.

## ctx.Skip()
keywords: skip nop do not run instruction cancel prevent
summary: Don't run the hooked instruction. Everything after it runs as usual.
see: Stop a value from changing, Never / always jump, Skip refused

### Syntax
```cpp
void Skip();
```

### Details
The cleanest way to stop one thing from happening: hook the instruction that subtracts health, writes a timer or decrements ammo, and Skip it. Only that **single instruction** is left out (execution continues right after it), so it is safe anywhere in a function.

Combine it with your own version of the instruction to change what it does: for `add dword ptr [rax], 0x19` (+25), write `Mem<int>(ctx.rax) -= 20; ctx.Skip();` to make it -20 instead.

What skipping means for different instructions:

```text
mov / add / sub / inc / dec to memory   the memory isn't changed
mov reg, ...                            the register keeps its old value (set ctx.reg yourself)
cmp / test                              the flags stay as they were (set ctx.rflags)
jcc (conditional jump)                  never jump
jmp                                     fall through to the next instruction (rarely sensible)
call                                    the function is never called; rax keeps its old value
push / pop / add rsp / sub rsp / ret    refused: skipping these breaks the stack
```

Skipping a stack-moving instruction is refused: x90 checks the instruction when it hooks it, and at the hit runs it anyway and prints `ctx.Skip() was ignored: the hooked instruction moves the stack pointer...` once per build. `call` is allowed (its push and the callee's ret cancel out).

### Example
```cpp
// dec dword ptr [rbx+0x24]   (ammo - 1)
HOOK("game.exe+20F14") {
    ctx.Skip();   // infinite ammo
}
```

### Notes
If the skipped call's result is used afterwards, set `ctx.rax` (or `ctx.xmm[0]`) to the value it should have returned.

## ctx.Return()
keywords: return value early exit replace function result
summary: Return from the function straight away, without running it. Only at a function's first instruction.
see: Original("address"), Make a function return something, Return() refused

### Syntax
```cpp
void Return();                          // for void functions: rax untouched
template <class T> void Return(T v);    // rax, or xmm0 for float/double
```

### Details
`Return(v)` puts *v* where the caller looks for the result and returns to the caller, skipping the whole function:

```text
Return(true) / Return(5) / Return(ptr)   rax
Return(1.5f)                             xmm0.f   (float)
Return(1.5)                              xmm0.d   (double)
Return()                                 nothing set (void functions)
```

This only works on a function's **first instruction**, where `[rsp]` is the return address. Elsewhere x90 refuses it: all your register changes for that hit are undone, the game's own code runs, and the output says so once. Use `ctx.Skip()` mid-function.

To change a result rather than replace the function, call the real function yourself through [[Original("address")]] and Return something based on its result.

### Example
```cpp
// bool IsCheatDetected()
HOOK("game.exe+8810") {
    ctx.Return(false);
}
```

### Notes
Match the function's real return type: `Return(1)` sets rax, `Return(1.0f)` sets xmm0, and a caller expecting the other reads garbage. A function returning a large struct by value gets a hidden pointer in rcx and must return it in rax: don't `Return` those unless you fill the struct.

## ctx.Arg<T>(i)
keywords: argument parameter args function arguments rcx rdx r8 r9 stack shadow home
summary: Argument i (from 0) of the function, at its first instruction.
see: Calling convention (Windows x64), Function entry vs inside a function

### Syntax
```cpp
template <class T> T Arg(int i) const;
```

### Details
Follows the Windows x64 calling convention:

```text
i    integer / pointer     float / double
0    rcx                   xmm0
1    rdx                   xmm1
2    r8                    xmm2
3    r9                    xmm3
4+   [rsp + 8 + 8*i]       (same slot)       on the stack, past the return address and 4 home slots
```

Each argument has one slot: `Arg<float>(1)` reads xmm1, `Arg<int>(1)` reads edx, `Arg<uint64_t>(5)` reads the stack at `rsp+0x30`.

For a member function, argument 0 is `this` (the object): its fields are `Mem<T>(self + offset)`.

To **change** an argument, write its register: `ctx.rdx = 500` changes argument 1, `ctx.xmm[2].f = 1.5f` a float argument 2, `Write<int>(ctx.rsp + 0x28, 7)` argument 4.

### Example
```cpp
// void Player::TakeDamage(float amount)  - this in rcx, amount in xmm1
HOOK("game.exe+4A2C0") {
    uint64_t self = ctx.Arg<uint64_t>(0);
    float amount = ctx.Arg<float>(1);
    Print("%p takes %.1f\n", (void*)self, amount);
    ctx.xmm[1].f = amount / 2;   // half damage
}
```

### Notes
Only meaningful at the first instruction: a few instructions in, those registers already hold other things and `rsp` has moved. Structs larger than 8 bytes are passed as a pointer to a copy.

## ctx.rflags
keywords: flags zf cf sf of pf jump condition jne je jl jg branch eflags
summary: The CPU flags at the hook: change them to steer a conditional jump.
see: Condition codes, Never / always jump, cmp, test

### Syntax
```cpp
uint64_t rflags;
```

### Details
The flag bits you will use:

```text
bit  mask    flag  set when
0    0x001   CF    carry / unsigned borrow (a < b unsigned after cmp a, b)
2    0x004   PF    the low byte of the result has an even number of 1 bits
4    0x010   AF    carry out of bit 3 (BCD; almost never used)
6    0x040   ZF    the result is zero (a == b after cmp)
7    0x080   SF    the result is negative (its top bit is 1)
10   0x400   DF    string instructions go downwards (keep it 0)
11   0x800   OF    signed overflow
```

Hook a **conditional jump itself** and set the flags its condition reads:

```text
je / jz     jumps when ZF=1          force: |= 0x40     prevent: &= ~0x40
jne / jnz   jumps when ZF=0          force: &= ~0x40    prevent: |= 0x40
jb / jc     jumps when CF=1          force: |= 0x1      prevent: &= ~0x1
jl          jumps when SF != OF      force: SF=1, OF=0  (|= 0x80, &= ~0x800)
jg          jumps when ZF=0, SF=OF   force: clear ZF, SF and OF
```

The [[Condition codes]] table lists all sixteen. Simpler alternatives: `ctx.Skip()` on a jump means never jump.

### Example
```cpp
// jne game.exe+1C40   (skips the "you win" code unless equal)
HOOK("game.exe+1B9E") {
    ctx.rflags |= 0x40;   // ZF = 1: jne falls through, always
}
```

### Notes
Flags are only meaningful right after the instruction that set them. Hook the jump, not something earlier. The flags are restored last, after every register, so nothing in the thunk disturbs them.

## Context layout
keywords: context struct layout offsets size 0x190 action asm thunk
summary: The exact memory layout of ctx, for asm-minded readers and debugging.
see: What happens at a hooked instruction, ctx registers

### Details
`memhook::Context` is 0x190 bytes, filled and reloaded by the thunk by offset:

```text
offset  field         offset  field
0x00    rax           0x48    r9
0x08    rcx           0x50    r10
0x10    rdx           0x58    r11
0x18    rbx           0x60    r12
0x20    rsp (ro)      0x68    r13
0x28    rbp           0x70    r14
0x30    rsi           0x78    r15
0x38    rdi           0x80    rflags
0x40    r8            0x88    action  (0 run, 1 Skip, 2 Return)
0x90    xmm[0]   ...  0x180   xmm[15]   (16 bytes each)
```

The general registers are in hardware register-number order (rax=0 ... r15=15), which is why the thunk can store them in a loop. `rsp` holds the stack pointer **at the hooked instruction** (what the game had, not the thunk's). `action` is what Skip/Return set; any other value counts as 0.

### Notes
`static_assert`s in memhook.h pin these offsets; the thunk would break if they moved.

## Threads and speed
keywords: thread safe atomic static concurrency performance hits per second slow
summary: A HOOK runs on whichever game thread got there, possibly several at once.
see: Print(format, ...), Watch(name, value), Exceptions in your code

### Details
The game thread **waits** while your HOOK runs, so a slow HOOK slows the game. What things cost:

```text
reading / writing memory, Mem, Ptr     nanoseconds
Watch()                                a string compare and a store: fine on every hit
the thunk itself                       saves and restores 16 GP + 16 xmm registers: well under a microsecond
Print()                                formats text and takes a spinlock: throttle it
Aob() / AobAll()                       scans memory: milliseconds or more, never per hit
Sleep, waiting on a lock, file I/O     freezes that game thread: don't
```

Two threads can run the same HOOK at the same time. `static` and global variables are shared by both, so counters should be `std::atomic` (or `InterlockedIncrement`). For a value you only overwrite ("the last player pointer seen") a plain `uint64_t` is fine: 8-byte aligned stores are atomic on x64.

A HOOK that runs for more than **3 seconds** is treated as hung: the watchdog stops it, the game thread carries on, and that HOOK is switched off until you rebuild.

### Example
```cpp
#include <atomic>
std::atomic<int> g_hits;
HOOK("game.exe+1A2B30") {
    if (++g_hits % 1000 == 0) Print("%d hits\n", g_hits.load());
}
```

### Notes
If the game thread has less than 16 KB of stack left when it reaches the HOOK, that hit is skipped (and reported once): running your code there could overflow the game's stack.
