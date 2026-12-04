---
category: Jumps & calls
---

## jmp
encodings: EB cb (short)  E9 cd (near)  FF /4 (indirect)  FF /5 (far)
summary: Jump unconditionally.
example: jmp 0x1005 (from 0x1000)
bytes: EB 03
see: call, Relative jump maths, Force a jump

### Details
EB jumps -128..+127 bytes, E9 anywhere within 2 GB, both relative to the end of the instruction. FF /4 jumps to an address held in a register or memory (switch tables, thunks, import stubs: FF 25 is jmp [rip+disp]).

### Pseudocode
```c
rip = target;
```

### Tip
Target = address of the next instruction + offset. To skip a block, overwrite its first bytes with EB and the distance to jump.

### Kinds of jump
```text
EB rel8           short, -128..+127
E9 rel32          near, +-2 GB
FF 25 rel32       jmp [rip+X]: import thunks, and 14-byte absolute detours (X = 0)
FF E0             jmp rax: switch tables, tail calls through a pointer
```
A `jmp` at the very end of a function to another function's start is a tail call: the callee returns straight to your caller.

## call
encodings: E8 cd  FF /2 (indirect)
summary: Call a function.
example: call qword ptr [rip+0x7DA7]
bytes: FF 15 A7 7D 00 00
see: ret, Fn<Signature>(address), Calling convention (Windows x64), Relative jump maths

### Details
Pushes the address of the next instruction, then jumps. E8 is relative (like E9); FF 15 calls through a pointer in memory (imported functions), FF D0 calls rax (virtual functions, callbacks).

### Pseudocode
```c
push(next instruction); rip = target;
```

### Tip
NOP the whole call (5 bytes for E8: 0F 1F 44 00 00) to stop a function running, as long as nothing afterwards needs its return value in rax.

### Kinds of call
```text
E8 rel32               call func            direct: the target is in the bytes
FF 15 rel32            call [rip+X]         through the import table (another DLL)
FF D0                  call rax             a function pointer in a register
FF 50 28               call [rax+0x28]      a virtual call: vtable slot 5 (0x28 / 8)
41 FF D2               call r10             through r10 (often CFG-guarded calls)
```
At the call, the arguments are in rcx, rdx, r8, r9 (and xmm0-3); after it, the result is in rax or xmm0.

## ret
aliases: retn retf
encodings: C3  C2 iw (pop extra bytes)  CB / CA (far)
summary: Return from a function.
example: ret
bytes: C3
see: call, Return early with a value, ctx.Return()

### Details
Pops the return address and jumps there. C2 iw also removes iw bytes of arguments (32-bit stdcall). The return value is already in eax/rax (or xmm0 for floats).

### Pseudocode
```c
rip = pop();   // ret n: then rsp += n
```

### Tip
Writing C3 at a function's first byte makes it do nothing (void functions). For a return value, put it in eax first: 31 C0 C3 returns 0, B0 01 C3 returns true.

### Patching with ret
```text
C3                 return immediately (at the entry)
C2 08 00           ret 8: also drop 8 bytes of arguments (32-bit stdcall)
F3 C3              rep ret: an old AMD branch-predictor hint, same as C3
```
Only patch `ret` at a function's first instruction: in the middle, the stack holds locals and saved registers, not the return address.

## loop
aliases: loope loopne
encodings: E2 cb  E1 cb (loope)  E0 cb (loopne)
summary: Decrement rcx and jump if it is not zero.
example: loop -0x7 (back to 5 bytes before itself)
bytes: E2 F9

### Details
loop decrements rcx (ecx) without touching flags and jumps while it is non-zero. Rare in compiled code (dec + jnz is faster) but common in hand-written assembly and packers.

### Pseudocode
```c
rcx = rcx - 1; if (rcx != 0) rip = target;
```

## jrcxz
aliases: jecxz jcxz
encodings: E3 cb
summary: Jump if rcx (ecx) is zero.
example: jrcxz +0x10
bytes: E3 10

### Details
Tests the count register directly, without flags. Usually guards a loop that should run zero times.

### Pseudocode
```c
if (rcx == 0) rip = target;
```

