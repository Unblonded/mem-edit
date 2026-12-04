---
category: Data movement
---

## mov
aliases: movabs
encodings: 88 /r  89 /r  8A /r  8B /r  B0+r ib  B8+r id/io  C6 /0 ib  C7 /0 id
summary: Copy a value from the source to the destination.
example: mov eax, dword ptr [rcx+0x24]
bytes: 8B 41 24
see: movzx, movsx, lea, Mem<T>(address), Freeze a value by NOPing its write

### Details
The workhorse: register to register, memory to register (load, 8A/8B) or register to memory (store, 88/89), or an immediate into either (B8+r, C7). It never changes flags. There is no memory-to-memory form, so copies go through a register. Writing a 32-bit register (eax) zeroes the upper half of the 64-bit register (rax); 8- and 16-bit writes leave the rest alone. With REX.W, B8+r takes a full 64-bit immediate (often shown as movabs).

### Pseudocode
```c
dst = src;
```

### Tip
A store such as 89 41 24 (mov [rcx+0x24], eax) is what 'Find out what writes' usually lands on. NOP it to stop the game updating the value, or change the source register.

### Encoding notes
```text
8B /r      mov r32, r/m32        load    (48 8B: 64-bit)
89 /r      mov r/m32, r32        store   (48 89: 64-bit)
8A / 88    the 8-bit load / store
B8+r id    mov r32, imm32        zero-extends: mov eax, 1 clears the top of rax
48 C7 /0   mov r/m64, imm32      sign-extended to 64 bits
48 B8+r io mov r64, imm64        movabs: the only 8-byte immediate
A1 / A3    mov eax/rax <-> [moffs64]   absolute 64-bit address (rare)
```
The same `mov` can be written two ways for register to register (`8B C1` and `89 C8` are both `mov eax, ecx`), which is why signatures from different compilers don't always match.

## movzx
encodings: 0F B6 /r (from byte)  0F B7 /r (from word)
summary: Load a smaller value and zero-extend it.
example: movzx eax, byte ptr [rcx]
bytes: 0F B6 01
see: movsx, mov, Types

### Details
Reads an 8- or 16-bit value and fills the upper bits with zeros, so a byte of 0xFF becomes 255. Used for unsigned bytes and shorts: bools, small counters, enum values, characters.

### Pseudocode
```c
dst = (unsigned)src;   // zero-extended
```

### Tip
If a scan finds a 1-byte value, the code reading it is usually a movzx.

## movsx
aliases: movsxd
encodings: 0F BE /r (byte)  0F BF /r (word)  REX.W 63 /r (movsxd, dword)
summary: Load a smaller value and sign-extend it.
example: movsxd rax, ecx
bytes: 48 63 C1
see: movzx, movsxd, cbw / cwde / cdqe

### Details
Like movzx but copies the sign bit upward, so a byte of 0xFF becomes -1. movsxd widens a signed 32-bit int to 64 bits, typically right before using it as an array index.

### Pseudocode
```c
dst = (signed)src;     // sign-extended
```

### Tip
movsxd rax, ecx followed by [base+rax*8] is a classic array access: ecx is the index.

## lea
encodings: 8D /r
summary: Compute an address without touching memory.
example: lea rcx, [rip+0x1234]
bytes: 48 8D 0D 34 12 00 00
see: mov, SIB byte, imul

### Details
Load Effective Address evaluates the bracket expression ([base + index*scale + disp]) and stores the address itself, not what it points at. No flags change. Compilers also use it as a fast multiply-add: lea eax, [rcx+rcx*2] is ecx*3. With RIP-relative addressing it loads the address of a global or string.

### Pseudocode
```c
dst = base + index * scale + disp;   // the address itself, nothing is read
```

### Tip
lea reg, [rip+disp32] points at a global. The four disp32 bytes change every build, so wildcard them in AOB signatures, then resolve the result to find the global.

### In game code
```text
lea rcx, [rbx+0x30]          &this->member        (pass a pointer to a field)
lea rdx, [rip+X]             &global / "string"   (a constant's address)
lea eax, [rcx+rcx*2]         x * 3
lea eax, [rcx+rdx-1]         a + b - 1            (no flags changed)
lea rsp, [rbp-0x20]          frame restore in epilogues
```
`lea` never touches memory: `lea rax, [0]` is fine. That makes it the compiler's favourite three-operand add.

## xchg
encodings: 86 /r  87 /r  90+r (with eax/rax)
summary: Swap two values.
example: xchg eax, ecx
bytes: 91
see: xadd, cmpxchg, lock

### Details
Exchanges a register with a register or memory. With a memory operand it is implicitly atomic (locked), so it doubles as a spin-lock primitive. 90 is xchg eax, eax, which is why it is the one-byte NOP.

### Pseudocode
```c
tmp = dst; dst = src; src = tmp;   // with memory: always atomic
```

## cmovcc
aliases: cmove cmovne cmovl cmovg cmovb cmova cmovz cmovnz
encodings: 0F 40+cc /r
summary: Move only if a condition holds.
example: cmovl eax, ecx
bytes: 0F 4C C1
zydis: cmovo cmovno cmovb cmovnb cmovz cmovnz cmovbe cmovnbe cmovs cmovns cmovp cmovnp cmovl cmovnl cmovle cmovnle
see: setcc, Condition codes, jo

### Details
Copies the source into the destination when the condition (same codes as jcc) is true; otherwise does nothing. Compilers use it to avoid a branch, for example min/max or clamping a value.

Condition codes:
```text
0  o   overflow                       OF = 1
1  no  no overflow                    OF = 0
2  b   below (unsigned <)             CF = 1
3  ae  above or equal (unsigned >=)   CF = 0
4  e   equal / zero                   ZF = 1
5  ne  not equal / not zero           ZF = 0
6  be  below or equal (unsigned <=)   CF = 1 or ZF = 1
7  a   above (unsigned >)             CF = 0 and ZF = 0
8  s   sign (result negative)         SF = 1
9  ns  not sign (result >= 0)         SF = 0
A  p   parity even                    PF = 1
B  np  parity odd                     PF = 0
C  l   less (signed <)                SF != OF
D  ge  greater or equal (signed >=)   SF = OF
E  le  less or equal (signed <=)      ZF = 1 or SF != OF
F  g   greater (signed >)             ZF = 0 and SF = OF
```

### Pseudocode
```c
if (cc) dst = src;
```

### Tip
To always take the value, replace cmovcc with a plain mov of the same operands (8B /r), NOP-padding the spare byte.

## setcc
aliases: sete setne setl setg setb seta setz setnz
encodings: 0F 90+cc /0
summary: Set a byte to 1 or 0 from a condition.
example: sete al
bytes: 0F 94 C0
zydis: seto setno setb setnb setz setnz setbe setnbe sets setns setp setnp setl setnl setle setnle
see: cmovcc, Condition codes

### Details
Writes 1 into an 8-bit register or memory byte if the condition is true, else 0. This is how a comparison becomes a bool: cmp then sete al. Usually followed by movzx eax, al to widen it.

Condition codes:
```text
0  o   overflow                       OF = 1
1  no  no overflow                    OF = 0
2  b   below (unsigned <)             CF = 1
3  ae  above or equal (unsigned >=)   CF = 0
4  e   equal / zero                   ZF = 1
5  ne  not equal / not zero           ZF = 0
6  be  below or equal (unsigned <=)   CF = 1 or ZF = 1
7  a   above (unsigned >)             CF = 0 and ZF = 0
8  s   sign (result negative)         SF = 1
9  ns  not sign (result >= 0)         SF = 0
A  p   parity even                    PF = 1
B  np  parity odd                     PF = 0
C  l   less (signed <)                SF != OF
D  ge  greater or equal (signed >=)   SF = OF
E  le  less or equal (signed <=)      ZF = 1 or SF != OF
F  g   greater (signed >)             ZF = 0 and SF = OF
```

### Pseudocode
```c
dst8 = cc ? 1 : 0;
```

### Tip
To force a bool result, replace the 3-byte setcc with mov al, 1 (B0 01) plus a NOP (90).

## bswap
encodings: 0F C8+r
summary: Reverse the byte order of a register.
example: bswap eax
bytes: 0F C8

### Details
Turns 0x11223344 into 0x44332211. Used for big-endian data such as network packets and some file formats.

### Pseudocode
```c
dst = byteswap(dst);   // 0x11223344 -> 0x44332211
```

## cbw / cwde / cdqe
aliases: cbw cwde cdqe
encodings: 66 98 (cbw)  98 (cwde)  REX.W 98 (cdqe)
summary: Sign-extend the accumulator in place.
example: cdqe
bytes: 48 98

### Details
cbw widens al into ax, cwde widens ax into eax, cdqe widens eax into rax. Used before arithmetic on a value that was loaded narrower.

### Pseudocode
```c
ax = (int8_t)al;  eax = (int16_t)ax;  rax = (int32_t)eax;
```

## cwd / cdq / cqo
aliases: cwd cdq cqo
encodings: 66 99 (cwd)  99 (cdq)  REX.W 99 (cqo)
summary: Sign-extend the accumulator into the d register.
example: cdq
bytes: 99
see: idiv, cbw / cwde / cdqe

### Details
Fills edx (rdx) with copies of eax's (rax's) sign bit, making edx:eax a 64-bit (rdx:rax 128-bit) signed value. You almost always see it immediately before idiv.

### Pseudocode
```c
rdx = (rax < 0) ? -1 : 0;   // the sign spread into rdx, before idiv
```

## movd / movq
aliases: movd movq
encodings: 66 0F 6E /r (to xmm)  66 0F 7E /r (from xmm)  F3 0F 7E (movq xmm)
summary: Move between general registers and XMM registers.
example: movd xmm0, eax
bytes: 66 0F 6E C0

### Details
Copies 32 (movd) or 64 (movq) bits between a general-purpose register or memory and the low part of an XMM register, without converting. It is a bit copy, so 1.0f moves as 0x3F800000.

### Pseudocode
```c
xmm.low = gpr; rest = 0;   // or gpr = xmm.low: bits copied, not converted
```

## movsxd
aliases: movslq
encodings: REX.W 63 /r
summary: Sign-extend a 32-bit value into a 64-bit register.
example: movsxd rax, dword ptr [rcx+0x10]
bytes: 48 63 41 10
see: movsx, SIB byte

### Details
Copies a signed 32-bit int into a 64-bit register, filling the top half with copies of the sign bit. Compilers use it whenever an int is used as an array index or added to a pointer.

### Pseudocode
```c
dst64 = (int64_t)(int32_t)src;
```

### Tip
An int index into an array: the [base + rax*4] that follows is the element. The 32-bit source is the signed index you can change.

## movdqa / movdqu
aliases: movdqa movdqu vmovdqa vmovdqu
encodings: 66 0F 6F /r  66 0F 7F /r  F3 0F 6F /r  F3 0F 7F /r
summary: Copy 16 bytes between XMM registers and memory (integers).
example: movdqu xmm0, xmmword ptr [rdx]
bytes: F3 0F 6F 02

### Details
The integer twins of movaps / movups. movdqa requires a 16-byte aligned address (it faults otherwise), movdqu doesn't. Compilers use them to copy structs and to zero or fill memory 16 bytes at a time.

### Pseudocode
```c
dst128 = src128;
```

### Tip
A struct copy (position, stats block) often shows up as one or two of these instead of field-by-field movs. Freezing the copy freezes every field in it.

