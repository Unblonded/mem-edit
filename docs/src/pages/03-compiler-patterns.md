---
id: compiler-patterns
section: x86-64
summary: How common C++ compiles to x64, so you can read game code back into C++.
---
# Compiler patterns

Game code is compiled C++. The same handful of shapes appear everywhere; once you recognise them, disassembly reads like source.

## Struct fields

An object pointer in a register plus a constant offset is a field:

```text
mov eax, [rcx+0x18]        int hp = this->hp;          (offset 0x18)
movss xmm0, [rcx+0x20]     float speed = this->speed;
mov rax, [rcx+0x40]        Weapon* w = this->weapon;
mov eax, [rax+0x10]        int ammo = w->ammo;         (a pointer chain: [[rcx+0x40]+0x10])
```

The offsets are the struct layout. Collect them (x90's Structure dissector does this) and you have the class.

## Arrays and indexing

```text
mov eax, [rcx+rdx*4]            int a = arr[i];            (scale 4 = int/float)
mov rax, [rcx+rdx*8+0x30]       Item* p = this->items[i];  (pointer array at +0x30)
imul rdx, rdx, 0x38             i * sizeof(Entity) ...
mov eax, [rcx+rdx+0x10]         ... arr[i].hp              (element 0x38 bytes, field +0x10)
movsxd rdx, edx                 an int index widened to 64 bits first
```

`std::vector<T>` is three pointers: begin, end, capacity end. `count = (end - begin) / sizeof(T)` often appears as a `sub` then `sar` (or an `imul` by a magic number for odd sizes).

## Virtual calls

```text
mov rax, [rcx]            vtable = *(void***)this
call qword ptr [rax+0x28] vtable[5](this, ...)            (0x28 / 8 = slot 5)
```

The first 8 bytes of every polymorphic object point at its class's vtable (in `.rdata`, a static address): that's how you tell an object's class, and the pointer scanner's favourite base.

## Branches

```text
if (hp <= 0) Die();             cmp dword ptr [rcx+0x18], 0
                                jg skip
                                call Die
                              skip:

if (a == b && c) ...            cmp a, b ; jne else ; test c, c ; je else

x = cond ? a : b                cmp ... ; cmovl eax, ecx      (no branch at all)
```

The compiler usually tests the **opposite** of your `if` and jumps *past* the body. When you want the body to always run, NOP that jump; to never run it, make it a `jmp` ([[Force a jump]]).

## switch

A dense `switch` becomes a jump table:

```text
cmp ecx, 7                      ; case 0..7?
ja default
lea rdx, [rip+table]            ; module base or the table itself
movsxd rax, dword ptr [rdx+rcx*4]
add rax, rdx
jmp rax
```

The table holds 32-bit offsets. Sparse switches become a binary tree of `cmp`/`jl`/`je`.

## Booleans and returns

```text
xor eax, eax ; ret             return false / 0 / nullptr
mov al, 1 ; ret                return true
setg al ; ret                  return a > b
movzx eax, byte ptr [rcx+8]    bool b = this->flag   (bools are 1 byte)
test al, al ; je ...           if (!b) ...
```

## Integer maths

```text
lea eax, [rcx+rcx*2]           x * 3       lea does cheap multiply-adds
shl eax, 4                     x * 16
sar eax, 1                     x / 2   (signed; with a fix-up for negatives: cdq/sub)
imul eax, ecx, 0x64            x * 100
mov eax, 0x66666667            x / 10 (signed): multiply by a "magic" reciprocal,
imul ecx ; sar edx, 2           then shift the high half; no div instruction
and eax, 0x1F                  x % 32  (power of two)
```

## Floating point

```text
movss xmm0, [rcx+0x20]          load a float
mulss xmm0, [rip+X]             * a constant stored in .rdata (X is the constant)
addss xmm0, [rcx+0x24]
movss [rcx+0x20], xmm0          store
comiss xmm0, xmm1 ; jbe ...     if (a > b)   (unsigned-style jumps after float compares)
cvttss2si eax, xmm0             (int)f       truncation
cvtsi2ss xmm0, eax              (float)i
xorps xmm0, xmm0                0.0f
xorps xmm0, [rip+signmask]      -x           (flips the sign bit)
andps xmm0, [rip+absmask]       fabsf(x)
```

Float constants live in memory (`[rip+X]`), not in the instruction: changing one changes it for **all** code that shares it.

## Loops

```text
xor ebx, ebx                     for (int i = 0; i < n; i++)
loop:
  ...
  inc ebx
  cmp ebx, edi
  jl loop
```

Counting down to zero (`dec ecx ; jne loop`) and pointer loops (`add rcx, 8 ; cmp rcx, rdx ; jne loop`) are equally common.

## memset, memcpy, strings

```text
rep stosb                       memset(rdi, al, rcx)
rep movsb                       memcpy(rdi, rsi, rcx)
movups xmm0, [rdx] ; movups [rcx], xmm0     inlined 16-byte copies
```

Small `std::string`s (MSVC: up to 15 chars) are stored *inside* the object (SSO); longer ones through a pointer at the same offset. Size at +0x10, capacity at +0x18.

## Function prologue and epilogue

```text
mov [rsp+8], rbx           save nonvolatiles in the caller's home space
push rdi
sub rsp, 0x20              shadow space for the calls this function makes
...
mov rbx, [rsp+0x30]
add rsp, 0x20
pop rdi
ret
```

`mov rcx, [rip+__security_cookie] ; xor rcx, rsp ; mov [rsp+X], rcx` near the start and a `call __security_check_cookie` at the end are the `/GS` stack-buffer check of a function with a local array.

## Calls through imports

```text
call qword ptr [rip+X]           a Windows / DLL function through the import table (IAT)
mov rax, [rip+X] ; call rax      the same, through a register
```

Every call into another module goes through its IAT slot, so one hook on the slot's target catches them all.
