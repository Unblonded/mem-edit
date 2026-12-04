---
category: Modding recipes
kind: topics
blurb: Byte-level patching: NOPs, forcing and inverting jumps, early returns, constants, caves and finding things.
---

## NOP widths
aliases: nop multibyte fill erase padding
encodings: 1-9 bytes  (90, 66 90, 0F 1F /0 ...)
summary: Single-instruction NOPs of every length.
example: nop word ptr [rax+rax*1+0x0]
bytes: 66 0F 1F 44 00 00
see: nop, Freeze a value by NOPing its write

### Details
Fill a gap with **as few instructions as possible**: one long NOP is cheaper than many `90`s, and it keeps the disassembly readable.

```text
1  90                              nop
2  66 90                           nop (with a 66 prefix)
3  0F 1F 00                        nop dword ptr [rax]
4  0F 1F 40 00                     nop dword ptr [rax+0x0]
5  0F 1F 44 00 00                  nop dword ptr [rax+rax*1+0x0]
6  66 0F 1F 44 00 00               nop word ptr [rax+rax*1+0x0]
7  0F 1F 80 00 00 00 00            nop dword ptr [rax+0x0]        (disp32)
8  0F 1F 84 00 00 00 00 00         nop dword ptr [rax+rax*1+0x0]  (disp32)
9  66 0F 1F 84 00 00 00 00 00      nop word ptr [rax+rax*1+0x0]   (disp32)
```

Longer runs: combine them (10 = 9 + 1, 15 = 9 + 6, ...). The operands of `0F 1F` are never read: it touches no memory and no flags.

### Tip
The Patches tab and the Memory View assembler pick the right widths for you when you NOP an instruction.

## Freeze a value by NOPing its write
aliases: freeze infinite health god mode nop write
summary: Stop the game changing a value by erasing the instruction that writes it.
example: sub dword ptr [rcx+0x24], eax
bytes: 29 41 24
see: NOP widths, Stop a value from changing, Hook with C++ instead

### Details
1. Find the value with the Scanner.
2. Right-click it in the address list > *Find out what writes to this address*.
3. Make it change in the game (take damage). The instructions that wrote it are listed: often `sub`, `mov`, `dec` or `movss`.
4. Replace the instruction with a NOP of the same length: `29 41 24` (3 bytes) becomes `0F 1F 00`.

What to NOP, by instruction:

```text
sub [rcx+24], eax       the subtraction: value never goes down
mov [rcx+24], eax       the store: value never changes at all
dec [rcx+24]            ammo never decreases
movss [rcx+24], xmm0    a float store (F3 0F 11 41 24: 5 bytes)
```

### Notes
Check whether the same instruction also updates enemies (watch the trace with several objects). If it does, NOPing it makes everyone invincible: use a C++ hook that compares the object first ([[Only affect the player]]).

## Force a jump
aliases: always jump je to jmp unconditional
encodings: 7x cb -> EB cb    0F 8x cd -> 90 E9 cd
summary: Make a conditional jump always taken.
example: jmp +0x12
bytes: EB 10
see: Never jump, Invert a condition, Condition codes

### Details
**Short jcc** (`7x rel8`, 2 bytes): replace the opcode with `EB` (jmp rel8) and keep the offset.

```text
74 10                 je +0x12     ->   EB 10                 jmp +0x12
```

**Near jcc** (`0F 8x rel32`, 6 bytes): replace the two opcode bytes with `90 E9`. The jump still ends at the same address (6 bytes later), so the rel32 still points at the same target.

```text
0F 84 C0 00 00 00     je +0xC6     ->   90 E9 C0 00 00 00     nop ; jmp +0xC5
```

(`jmp +0xC5` from one byte later is the same target as `je +0xC6`.)

## Never jump
aliases: skip branch remove check fall through
encodings: short: 66 90    near: 66 0F 1F 44 00 00
summary: Make a conditional jump never taken.
example: nop   (66 90: the 2-byte nop)
bytes: 66 90
see: Force a jump, NOP widths

### Details
Overwrite the **whole** jump with a NOP of the same length, so execution always falls through to the next instruction:

```text
75 10                 jne +0x12    ->   66 90
0F 85 C0 00 00 00     jne +0xC6    ->   66 0F 1F 44 00 00
```

## Invert a condition
aliases: flip reverse condition negate
encodings: flip bit 0 of the condition nibble
summary: Swap je/jne, jl/jge, jb/jae, and the same for setcc and cmovcc.
example: jnz +0x12
bytes: 75 10
see: Condition codes, Force a jump

### Details
Condition codes come in pairs that differ only in the **lowest bit** of the opcode:

```text
70 jo   <-> 71 jno       78 js  <-> 79 jns
72 jb   <-> 73 jae       7A jp  <-> 7B jnp
74 je   <-> 75 jne       7C jl  <-> 7D jge
76 jbe  <-> 77 ja        7E jle <-> 7F jg
```

The same bit flips the near form (`0F 84` <-> `0F 85`), setcc (`0F 94` <-> `0F 95`) and cmovcc (`0F 44` <-> `0F 45`).

```text
74 10    je  +0x12   ->   75 10    jne +0x12
0F 8C    jl near     ->   0F 8D    jge near
```

Inverting is right when the check is *backwards* for you: "jump past the reward if the score is too low" becomes "jump past it if the score is high enough", and every low score gets the reward.

## Return early with a value
aliases: return true false zero one stub ret
summary: Make a function exit immediately with the result you choose.
example: xor eax, eax; ret
bytes: 31 C0 C3
see: ret, Make a function return something, Find a function's start

### Details
Write these at the function's **first instruction** (the stack is exactly as the caller left it, so `ret` returns to the caller):

```text
C3                       return (void)
31 C0 C3                 return 0 / false           (xor eax, eax ; ret)
B0 01 C3                 return true (bool in al)   (mov al, 1 ; ret)
B8 01 00 00 00 C3        return 1                   (mov eax, 1 ; ret)
48 83 C8 FF C3           return -1 (64-bit)         (or rax, -1 ; ret)
0F 57 C0 C3              return 0.0f / 0.0          (xorps xmm0, xmm0 ; ret)
```

A `bool` function's caller usually tests only `al`, but some test `eax`: `B8 01 00 00 00 C3` is safe for both.

On 32-bit **stdcall** functions the callee removes its arguments: use `C2 nn 00` (ret nn) with the argument bytes (`C2 08 00` for two 4-byte arguments).

### Notes
Patching mid-function with `ret` returns to garbage (the stack holds locals and saved registers there). Only at the entry.

## Change a constant
aliases: immediate value edit multiplier constant
summary: Edit the number baked into an instruction.
example: add eax, 0x64
bytes: 83 C0 64
see: Displacements and immediates, Little-endian immediates

### Details
The immediate is the **last bytes** of the instruction, little-endian:

```text
83 C0 05                 add eax, 5          ->  83 C0 64              add eax, 100
B8 64 00 00 00           mov eax, 100        ->  B8 0F 27 00 00        mov eax, 9999
C7 41 24 64 00 00 00     mov [rcx+0x24], 100 ->  C7 41 24 E7 03 00 00  mov [rcx+0x24], 999
```

Short forms like `83 /0 ib` hold only -128..127 (the byte is sign-extended). A bigger value needs a longer encoding (`81 /0 id`, 3 bytes more), which doesn't fit in place: use a cave, or the cave's *set value* box, which re-encodes it for you.

Floats are rarely immediates: `movss xmm0, [rip+X]` loads them from a constant in memory. Change the constant (it may be shared by other code), or hook the load.

## Code cave basics
aliases: cave trampoline hook detour inject jump back
summary: Run your own instructions at a hook point, then continue the original code.
example: jmp qword ptr [rip+0x0]
bytes: FF 25 00 00 00 00
see: Detours and trampolines, Relative jump maths, Hook with C++ instead

### Details
A cave is new executable memory that runs **your code plus the instructions you overwrote**:

```text
original:   game+100  29 43 18          sub [rbx+18], eax      <- 5+ bytes overwritten
            game+103  8B 43 18          mov eax, [rbx+18]
            game+106  ...
patched:    game+100  E9 xx xx xx xx    jmp cave
            game+105  90                nop (padding to the instruction boundary)
            game+106  ...
cave:       your code               e.g. cmp rbx, [player] ; je skip
            29 43 18                the stolen sub
            8B 43 18                the stolen mov
            E9 xx xx xx xx          jmp game+106
```

Rules:

- Overwrite **whole instructions** (here two: 3 + 3 = 6 bytes for a 5-byte jump), NOP the leftover.
- **Re-encode relative instructions** you move: a stolen `jcc`/`call` rel32 or `[rip+X]` operand must be recomputed for its new address (see [[Relative jump maths]]); a short `jcc` can't move at all.
- `E9 rel32` reaches +-2 GB: allocate the cave near the code. Otherwise use the 14-byte `FF 25 00 00 00 00` + 8-byte address.
- Preserve every register and flag your code doesn't mean to change (`pushfq` / `push` ... `pop` / `popfq`).

Right-click a function in the Memory View > *Detour this function* > *Trampoline cave* sets all of this up.

## Relative jump maths
aliases: rel32 offset target compute branch displacement
encodings: target = address of the NEXT instruction + rel
summary: Work out where a call or jump goes, and the bytes for a new one.
example: call +0x105
bytes: E8 00 01 00 00
see: RIP-relative addressing, Rel32(address), jmp, call

### Details
Every relative offset is **signed** and counted from the **end** of the instruction:

```text
EB rel8          jmp short   target = A + 2 + rel8
7x rel8          jcc short   target = A + 2 + rel8
E8 rel32         call        target = A + 5 + rel32
E9 rel32         jmp near    target = A + 5 + rel32
0F 8x rel32      jcc near    target = A + 6 + rel32
```

So `E8 00 01 00 00` at 0x1000 calls 0x1000 + 5 + 0x100 = **0x1105**.

To **write** a jump from A to B: `rel32 = B - (A + 5)`, stored little-endian. Backwards is negative:

```text
A = 0x140001000, B = 0x140000F00:  rel32 = 0xF00 - 0x1005 = -0x105 = FB FE FF FF
bytes: E9 FB FE FF FF
```

### Tip
When you move an instruction (as caves do) every relative offset in it must be recomputed. x90's detour code does this automatically; by hand, recompute `rel = target - (newAddress + length)`.

## Calling conventions (x64 Windows)
aliases: abi arguments registers rcx rdx r8 r9 shadow space volatile
summary: Where arguments and return values live.
example: mov rcx, rbx
bytes: 48 8B CB
see: Calling convention (Windows x64), ctx.Arg<T>(i)

### Details
Arguments 1-4: rcx, rdx, r8, r9 (xmm0-xmm3 for floats); the rest on the stack. Return: rax or xmm0. The caller reserves 32 bytes of shadow space. Volatile (may be clobbered by a call): rax rcx rdx r8-r11 xmm0-xmm5. Non-volatile (callee must preserve): rbx rbp rdi rsi rsp r12-r15 xmm6-xmm15. A member function receives `this` in rcx.

```text
mov rcx, rbx        ; this = the object kept in rbx
mov edx, 0x64       ; argument 1 = 100
movss xmm2, [...]   ; argument 2, a float, goes in xmm2 (its own slot)
call Player::Hit
```

### Tip
At a function's entry, `rcx` is usually the object: `[rcx+offset]` is a field of the player or entity.

## Calling conventions (x86)
aliases: cdecl stdcall thiscall fastcall 32-bit
summary: 32-bit argument passing.
example: push 0x1
bytes: 6A 01
see: Calling conventions (x64 Windows)

### Details
```text
cdecl      arguments pushed right to left; the CALLER cleans up (add esp, n after the call)
stdcall    WinAPI: the CALLEE cleans up with ret n
thiscall   MSVC member functions: this in ecx, the rest on the stack, callee cleans up
fastcall   first two in ecx, edx
return     eax (edx:eax for 64-bit values), floats in st(0)
```

A typical cdecl call: `6A 01` (push 1), `50` (push eax), `E8 ...` (call), `83 C4 08` (add esp, 8).

## Find a function's start
aliases: prologue epilogue function start entry boundary
summary: Recognise prologues, epilogues and the padding between functions.
example: sub rsp, 0x28
bytes: 48 83 EC 28
see: Function entry vs inside a function, push, ret

### Details
Functions usually start right after a run of `CC` (int3) or `90` padding, aligned to 16 bytes, with one of:

```text
48 89 5C 24 08         mov [rsp+8], rbx        save a nonvolatile in the home space
48 89 4C 24 08         mov [rsp+8], rcx        spill argument 0 (debug builds)
40 53                  push rbx                (with a redundant REX)
40 55 / 55             push rbp
48 83 EC 28            sub rsp, 0x28           reserve shadow space + locals
48 81 EC 00 01 00 00   sub rsp, 0x100          bigger frames
48 8B C4               mov rax, rsp            frames that use rax as a temporary base
```

And end with `add rsp, n` / `pop ...` / `C3` (ret), or a `jmp` to another function (a tail call).

### Tip
In x64 every non-leaf function has an entry in the module's exception directory (`.pdata`): x90's *Decompile function here* uses it to find the exact start. The C++ hook code uses the same table to tell a function's entry from its middle.

## Find what reads a pointer
aliases: pointer chain multilevel base address static
summary: Turn a heap address into a stable pointer path.
example: mov eax, dword ptr [rcx+0x24]
bytes: 8B 41 24
see: Ptr(base, offsets...)

### Details
Heap addresses change every run. Use *Find out what accesses* on the value: an instruction like `mov eax, [rcx+0x24]` tells you the offset (0x24) and that rcx holds the object. Then find what holds rcx's value (scan for it as an 8-byte value), and repeat until you reach a static (green, module+offset) address. Or let the Pointer scan window do the search for you.

## Hook with C++ instead
aliases: c++ hook memhook cpp skip mem script high level
summary: Change what an instruction does without writing bytes.
example: add dword ptr [rcx], 0x19
bytes: 83 01 19
see: How C++ hooks work, ctx.Skip(), ctx.Return()

### Details
Right-click the instruction > *Detour this function* > *Hook with C++ here*. Your C++ runs just before the instruction with every register in `ctx`:

```cpp
// add dword ptr [rcx], 0x19   ->  subtract 20 instead
HOOK("game.exe+1A2B30") { Mem<int>(ctx.rcx) -= 20; ctx.Skip(); }
// at a function's entry: return 1 without running it
HOOK("game.exe+8810") { ctx.Return(1); }
```

No encoding, no caves, no NOP padding, conditions in plain C++. See the C++ Hooks guide.
