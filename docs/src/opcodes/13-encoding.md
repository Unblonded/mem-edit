---
category: Encoding
kind: topics
blurb: How x86-64 instructions are laid out byte by byte: prefixes, REX, opcode maps, ModRM, SIB, displacements, immediates and VEX.
---

## Instruction layout
aliases: format layout bytes structure anatomy
encodings: [legacy prefixes] [REX] opcode [ModRM] [SIB] [disp] [imm]
summary: How the bytes of one instruction fit together.
example: mov dword ptr [rcx+rax*4+0x10], 0x64
bytes: C7 44 81 10 64 00 00 00
see: ModRM byte, SIB byte, REX prefix, Legacy prefixes

### Details
Every instruction is 1 to **15** bytes, in this order:

```text
part              size        present when
legacy prefixes   0-4         66 67 F0 F2 F3 and segment overrides, any order
REX               0-1         40-4F, 64-bit code only, right before the opcode
                              (or a VEX C4/C5 / EVEX 62 prefix instead, for AVX)
opcode            1-3         xx, 0F xx, 0F 38 xx or 0F 3A xx
ModRM             0-1         the instruction has register/memory operands
SIB               0-1         ModRM.rm = 100 with a memory operand
displacement      0, 1, 4     ModRM.mod = 01 (1 byte) or 10 (4 bytes), or RIP/absolute forms
immediate         0,1,2,4,8   the instruction takes a constant
```

The example decoded:

```text
C7           opcode: mov r/m32, imm32 (group C7 /0)
44           ModRM  01 000 100   mod=01 (disp8 follows), reg=000 (/0), rm=100 (SIB follows)
81           SIB    10 000 001   scale=10 (*4), index=000 (rax), base=001 (rcx)
10           disp8  +0x10
64 00 00 00  imm32  100, little-endian
```

### Tip
Patch whole instructions. Writing only part of one leaves the leftover bytes to be decoded as garbage, and the CPU will happily execute that garbage.

## Legacy prefixes
aliases: prefix 66 67 f0 f2 f3 2e 3e 26 36 64 65 lock rep group
encodings: F0 F2 F3 | 2E 36 3E 26 64 65 | 66 | 67
summary: The one-byte prefixes and what each one does in 64-bit code.
example: lock add dword ptr [rcx], 0x1
bytes: F0 83 01 01
see: Operand-size and address prefixes, Segment prefixes (fs / gs), lock, rep, SSE prefixes and suffixes

### Details
At most one from each group; their order doesn't matter (but REX must still be last):

```text
group 1   F0  lock         make the read-modify-write on memory atomic
          F2  repne / bnd  repeat string op while not equal; selects sd / F2 SSE forms
          F3  rep / repe   repeat string op; selects ss / F3 SSE forms; pause = F3 90
group 2   2E  cs           ignored in 64-bit (also an old "branch not taken" hint)
          36  ss  3E  ds   ignored in 64-bit (3E is also "notrack" with CET)
          26  es           ignored in 64-bit
          64  fs           fs-relative address (TEB on x86)
          65  gs           gs-relative address (TEB on x64)
group 3   66  operand size 16-bit operands; selects pd / 66 SSE forms
group 4   67  address size 32-bit addresses (eax-based) in 64-bit code
```

`66`, `F2` and `F3` do double duty: on many SSE/SSE2 opcodes they are *mandatory prefixes* that pick a different instruction (`0F 10` is movups, `66 0F 10` movupd, `F3 0F 10` movss, `F2 0F 10` movsd).

## REX prefix
aliases: rex rex.w rex.r rex.x rex.b 48 49 4c 4d 41 44
encodings: 40-4F  (0100 W R X B)
summary: 64-bit operand size and access to r8-r15.
example: mov rax, qword ptr [rcx]
bytes: 48 8B 01
see: Register numbers, ModRM byte, SIB byte

### Details
```text
bit 3  W   1 = 64-bit operand size (48-4F)
bit 2  R   4th bit of ModRM.reg            -> r8-r15 / xmm8-15 as the reg operand
bit 1  X   4th bit of SIB.index            -> r8-r15 as the index
bit 0  B   4th bit of ModRM.rm, SIB.base, or the +r register in the opcode
```

Common values:

```text
40  no bits    lets byte ops use spl bpl sil dil instead of ah ch dh bh
41  B          mov eax, [r9]           41 8B 01
44  R          mov r8d, [rcx]          44 8B 01
48  W          mov rax, [rcx]          48 8B 01
49  W B        mov rax, [r9]           49 8B 01
4C  W R        mov r8, [rcx]           4C 8B 01
4D  W R B      mov r8, [r9]            4D 8B 01
```

REX must come **immediately before the opcode** (after any 66/F2/F3). A REX anywhere else is ignored.

### Tip
That's why so many x64 instructions start with 48: drop it and the same bytes operate on 32 bits (`48 8B 01` is `mov rax, [rcx]`, `8B 01` is `mov eax, [rcx]`).

### Notes
With any REX present, byte registers 4-7 mean spl, bpl, sil, dil; without REX they mean ah, ch, dh, bh. That's why an instruction can't use ah and r8b together.

## Register numbers
aliases: register encoding numbers eax ecx edx ebx esp ebp esi edi r8 r15 xmm
encodings: 0-7, plus 8 with REX
summary: The 4-bit number of every register, as ModRM, SIB and +r encode it.
example: mov r13, rcx
bytes: 49 89 CD
see: REX prefix, ModRM byte

### Details
```text
#   64   32    16   8 (no REX)  8 (REX)  xmm     #   64   32    16    8
0   rax  eax   ax   al          al       xmm0    8   r8   r8d   r8w   r8b
1   rcx  ecx   cx   cl          cl       xmm1    9   r9   r9d   r9w   r9b
2   rdx  edx   dx   dl          dl       xmm2    10  r10  r10d  r10w  r10b
3   rbx  ebx   bx   bl          bl       xmm3    11  r11  r11d  r11w  r11b
4   rsp  esp   sp   ah          spl      xmm4    12  r12  r12d  r12w  r12b
5   rbp  ebp   bp   ch          bpl      xmm5    13  r13  r13d  r13w  r13b
6   rsi  esi   si   dh          sil      xmm6    14  r14  r14d  r14w  r14b
7   rdi  edi   di   bh          dil      xmm7    15  r15  r15d  r15w  r15b
```

The order is a historical accident (a, c, d, b), but it matters: the hook [[Context layout]] stores registers in exactly this order.

The example: `89 /r` is mov r/m64, r64. ModRM `CD` = 11 001 101: mod=11 (register), reg=001 (rcx), rm=101 + REX.B = 1101 (r13). REX `49` = W + B.

## Opcode notation
aliases: /r /digit +r ib iw id io cb cw cd notation manual group
encodings: /r  /0-/7  +r  ib iw id io  cb cw cd
summary: How to read the encodings column of this reference and the Intel manuals.
example: add dword ptr [rcx], 0x5
bytes: 83 01 05
see: ModRM byte, Instruction layout

### Details
```text
/r       a ModRM byte follows; its reg field is a register operand
/0../7   a ModRM byte follows; its reg field is fixed to that digit and is part of the
         opcode (a "group": 83 /0 is add, 83 /5 sub, 83 /7 cmp)
+r       the register number is added to the opcode byte: B8+r is mov r32, imm32
         (B8 eax, B9 ecx, ... BF edi; REX.B for r8-r15)
ib iw    an 8- / 16-bit immediate follows
id io    a 32- / 64-bit immediate follows
cb cw cd a 1- / 2- / 4-byte code offset (relative branch target) follows
r/m32    a register or memory operand chosen by ModRM.rm, 32 bits wide
imm8     an immediate, sign-extended to the operand size when the operand is wider
```

The example: `83 /0 ib` = add r/m32, imm8. ModRM `01` = 00 000 001: mod=00 (memory, no displacement), reg=000 (the /0: add), rm=001 ([rcx]). Then `05`.

Group opcodes you will see constantly:

```text
80/81/83          /0 add  /1 or  /2 adc  /3 sbb  /4 and  /5 sub  /6 xor  /7 cmp
C0/C1/D0/D1/D3    /0 rol  /1 ror /2 rcl  /3 rcr  /4 shl  /5 shr  /7 sar
F6/F7             /0 test /2 not /3 neg  /4 mul  /5 imul /6 div  /7 idiv
FE/FF             /0 inc  /1 dec   FF only: /2 call  /4 jmp  /6 push
```

## ModRM byte
aliases: modrm mod reg rm addressing mode
encodings: mod(2) reg(3) rm(3)
summary: Chooses the operands: a register, or a memory address and its displacement size.
example: mov eax, dword ptr [rcx+0x24]
bytes: 8B 41 24
see: SIB byte, RIP-relative addressing, Register numbers

### Details
```text
bits 7-6  mod   00 [rm]   01 [rm + disp8]   10 [rm + disp32]   11 rm is a register
bits 5-3  reg   a register (/r) or an opcode extension (/digit); REX.R adds bit 3
bits 2-0  rm    a register or a base register; REX.B adds bit 3
```

What each `rm` means with a memory `mod` (64-bit code):

```text
rm    mod=00              mod=01              mod=10
000   [rax]               [rax+disp8]         [rax+disp32]
001   [rcx]               [rcx+disp8]         [rcx+disp32]
010   [rdx]               [rdx+disp8]         [rdx+disp32]
011   [rbx]               [rbx+disp8]         [rbx+disp32]
100   SIB follows         SIB + disp8         SIB + disp32
101   [rip+disp32]  (!)   [rbp+disp8]         [rbp+disp32]
110   [rsi]               [rsi+disp8]         [rsi+disp32]
111   [rdi]               [rdi+disp8]         [rdi+disp32]
```

Two special cases fall out of this table and explain a lot of encodings you'll see:

- **rsp / r12 as a base always need a SIB byte** (rm=100 is taken by "SIB follows"): `mov eax, [rsp+8]` is `8B 44 24 08`.
- **rbp / r13 as a base can't use mod=00** (that's RIP-relative): `[rbp]` is encoded as `[rbp+0]`, `8B 45 00`.

Reading a ModRM in hex: `41` = 0100 0001 = mod 01, reg 000, rm 001: `[rcx+disp8]` with eax. `C8` = 1100 1000 = mod 11, reg 001, rm 000: register to register, ecx and eax.

## SIB byte
aliases: sib scale index base scaled array
encodings: scale(2) index(3) base(3)
summary: Scaled-index addressing: [base + index*scale + disp].
example: mov eax, dword ptr [rcx+rax*4]
bytes: 8B 04 81
see: ModRM byte, lea

### Details
```text
bits 7-6  scale   00 *1   01 *2   10 *4   11 *8
bits 5-3  index   a register (REX.X adds bit 3); 100 with no REX.X = no index
bits 2-0  base    a register (REX.B adds bit 3); 101 with mod=00 = no base, disp32 follows
```

So:

```text
8B 04 81                 [rcx + rax*4]           SIB 81 = 10 000 001
8B 44 24 08              [rsp + 8]               SIB 24 = 00 100 100: no index, base rsp
8B 04 25 60 00 00 00     [0x60]                  SIB 25: no index, no base: absolute disp32
8B 04 C5 00 10 00 00     [rax*8 + 0x1000]        no base: scaled index + disp32
```

### Tip
The scale tells you the element size of an array: `*4` int or float, `*8` pointer, double or int64, `*2` short or wchar_t. `[rcx+rax*8+0x10]` is element `rax` of a pointer array that starts 0x10 into the object at rcx.

## RIP-relative addressing
aliases: rip relative disp32 global static variable
encodings: ModRM mod=00 rm=101 + disp32
summary: Address = the next instruction's address + disp32.
example: mov eax, dword ptr [rip+0x5BA5]
bytes: 8B 05 A5 5B 00 00
see: Rel32(address), Relative jump maths, AOB hooks (aob:module:pattern)

### Details
How x64 code reaches globals, constants, vtables, strings and imported function pointers. The displacement is counted from the **end of the instruction**, including any immediate after it:

```text
8B 05 A5 5B 00 00               mov eax, [rip+0x5BA5]        target = addr + 6 + 0x5BA5
C7 05 xx xx xx xx 01 00 00 00   mov dword ptr [rip+X], 1     target = addr + 10 + X
FF 15 xx xx xx xx               call [rip+X]                 an imported function (IAT slot)
48 8D 0D xx xx xx xx            lea rcx, [rip+X]             a string or table's address
```

The disp32 changes whenever code or data move between builds of the game, but the target is the same object, which makes RIP-relative instructions the best way to find globals with a signature.

### Tip
In AOB signatures wildcard the four displacement bytes (`8B 05 ?? ?? ?? ??`); in C++ follow them with [[Rel32(address)]]. In 32-bit code there is no RIP-relative mode: the same ModRM means an absolute `[disp32]`.

## Displacements and immediates
aliases: displacement immediate sign extension imm8 imm32 imm64 movabs size
encodings: disp8 disp32  imm8 imm16 imm32 imm64
summary: How constants and offsets are sized and sign-extended.
example: add rax, -0x1
bytes: 48 83 C0 FF
see: Little-endian immediates, Change a constant

### Details
- A **disp8** is sign-extended: `[rcx-8]` has disp8 `F8`. Offsets -128..127 fit in one byte; anything else takes four.
- An **imm8** on a wider operation (the `83` group, `6B` imul, `6A` push) is sign-extended: `48 83 C0 FF` adds -1 to rax.
- A 64-bit operation still takes at most an **imm32**, sign-extended to 64 bits. The only 64-bit immediate is `mov r64, imm64` (`REX.W B8+r io`, shown as `movabs`), plus `mov rax, [moffs64]` (`48 A1`) with a 64-bit absolute address.
- So `mov rax, 0xFFFFFFFF` can't be `48 C7 C0 FF FF FF FF` (that's -1); assemblers emit `B8 FF FF FF FF` (mov eax, which zero-extends) instead.

### Tip
When patching a constant, check which form the instruction uses: an `83 /0 ib` add can hold only -128..127. A bigger value needs the `81 /0 id` form, which is 3 bytes longer.

## Operand-size and address prefixes
aliases: 66 67 prefix operand size default 64 bit zero extend
encodings: 66 (16-bit operand)  67 (32-bit address)
summary: Change the operand or address size; and the default sizes of x64.
example: mov word ptr [rcx], ax
bytes: 66 89 01
see: REX prefix, Legacy prefixes

### Details
In 64-bit code the **default operand size is 32 bits**:

```text
no prefix       32-bit         89 01        mov [rcx], eax
66              16-bit         66 89 01     mov [rcx], ax
REX.W (48)      64-bit         48 89 01     mov [rcx], rax
66 + REX.W      64-bit         (W wins)
byte opcodes    8-bit          88 01        mov [rcx], al   (their own opcodes)
```

Instructions that default to **64 bits** without REX.W: `push`, `pop`, `call`, `ret`, `jmp` and `jcc` near, `loop`, `enter`, `leave`, and moves to and from control registers.

Writing a **32-bit register zero-extends** into the full 64-bit register (`mov eax, 1` clears the top half of rax). Writing an 8- or 16-bit register leaves the other bits alone. That's why compilers write `xor eax, eax` (2 bytes) to zero rax.

`67` switches the *address* size to 32 bits: `67 8B 01` is `mov eax, [ecx]`. Rare in normal code.

## Segment prefixes (fs / gs)
aliases: fs gs teb peb segment 64 65 tls thread local
encodings: 2E CS  36 SS  3E DS  26 ES  64 FS  65 GS
summary: Thread-local and process structures.
example: mov rax, qword ptr gs:[0x60]
bytes: 65 48 8B 04 25 60 00 00 00
see: Legacy prefixes

### Details
In 64-bit code cs/ds/es/ss are flat and their prefixes are ignored. fs and gs keep a base address: on x64 Windows **gs points at the TEB** (Thread Environment Block) of the running thread.

```text
gs:[0x08]   stack base          gs:[0x10]   stack limit
gs:[0x30]   the TEB itself      gs:[0x40]   process id     gs:[0x48]   thread id
gs:[0x58]   TLS array (thread_local variables)
gs:[0x60]   the PEB             PEB+0x02 = BeingDebugged   PEB+0x10 = image base
```

On 32-bit Windows the same lives in fs: `fs:[0x18]` the TEB, `fs:[0x30]` the PEB, `fs:[0]` the SEH chain.

### Tip
`mov rax, gs:[0x58]` followed by `mov rax, [rax+rcx*8]` is a `thread_local` access (rcx = the module's TLS index). `gs:[0x60]` then `+2` is the classic `IsDebuggerPresent` check, inlined.

## Two- and three-byte opcodes
aliases: 0f escape 0f38 0f3a opcode map
encodings: 0F xx  0F 38 xx  0F 3A xx
summary: The extended opcode maps.
example: je +0x106
bytes: 0F 84 00 01 00 00
see: VEX prefix (AVX), Opcode notation

### Details
```text
map         first bytes   holds
1 (legacy)  xx            the original 8086/386 instructions: mov, add, jcc short, call...
2           0F xx         movzx/movsx, jcc near (0F 80-8F), setcc (0F 90-9F), cmovcc
                          (0F 40-4F), imul r,r/m (0F AF), bt*, bsf/bsr, SSE (0F 10-7F,
                          C2-FF), syscall (0F 05), ud2 (0F 0B), cpuid (0F A2), nop (0F 1F)
3           0F 38 xx      SSSE3/SSE4 (pshufb, pmulld, ptest), crc32, movbe
4           0F 3A xx      SSE4 with an imm8 (roundss, pextrd, pinsrd, blendps, palignr)
```

VEX/EVEX-prefixed (AVX) instructions use the same maps, selected by a field in the prefix instead of the escape bytes.

## SSE prefixes and suffixes
aliases: ps pd ss sd mandatory prefix 66 f2 f3 sse naming
encodings: none ps  66 pd  F3 ss  F2 sd
summary: How one SSE opcode becomes four instructions, and how to read their names.
example: addss xmm0, dword ptr [rcx]
bytes: F3 0F 58 01
see: Legacy prefixes, ctx.xmm[]

### Details
```text
prefix   suffix   meaning              0F 58 is      0F 10 is
-        ps       packed single (4x)   addps         movups
66       pd       packed double (2x)   addpd         movupd
F3       ss       scalar single (1x)   addss         movss
F2       sd       scalar double (1x)   addsd         movsd
```

The same pattern holds for 0F 51 sqrt, 0F 59 mul, 0F 5C sub, 0F 5D min, 0F 5E div, 0F 5F max, 0F C2 cmp. Integer SIMD (`p...` names: paddd, pxor) uses `66` for the 128-bit xmm form.

### Tip
Scalar (ss/sd) instructions only change the low lane; packed ones work on all of them. In a hook, a value loaded by `movss` is `ctx.xmm[n].f`, by `movsd` `ctx.xmm[n].d`.

## VEX prefix (AVX)
aliases: vex c4 c5 avx ymm vvvv three operand
encodings: C5 [R vvvv L pp]  /  C4 [R X B mmmmm] [W vvvv L pp]
summary: The 2- and 3-byte prefix of AVX instructions: three operands and 256-bit ymm.
example: vaddss xmm0, xmm1, dword ptr [rcx]
bytes: C5 F2 58 01
see: VEX / AVX forms, Two- and three-byte opcodes

### Details
VEX replaces REX, the mandatory 66/F2/F3 prefix and the 0F escape with one compact prefix, and adds a **third register operand** (non-destructive: `vaddss xmm0, xmm1, xmm2` doesn't overwrite xmm1).

```text
C5 (2-byte):  byte1 = R' vvvv' L pp           map 0F implied
C4 (3-byte):  byte1 = R' X' B' mmmmm
              byte2 = W vvvv' L pp
fields:  R' X' B'  REX bits, stored inverted (1 means 0)
         vvvv'     the extra source register, inverted (1111 = xmm0 / unused)
         L         0 = 128-bit xmm, 1 = 256-bit ymm
         pp        00 none, 01 66, 10 F3, 11 F2   (the mandatory prefix)
         mmmmm     00001 0F, 00010 0F 38, 00011 0F 3A
```

The example: `C5 F2` = 1 1110 0 10: R'=1 (no REX.R), vvvv'=1110 so vvvv=0001 (xmm1), L=0, pp=10 (F3). Then `58` addss, ModRM `01` = [rcx] with reg xmm0. So `vaddss xmm0, xmm1, [rcx]`.

EVEX (`62`, AVX-512) is a 4-byte cousin with 32 registers, mask registers (k0-k7) and 512-bit zmm.

### Notes
In 32-bit code `C4`/`C5` are also `les`/`lds`; the R'/X' bits being 1 is what tells them apart.

## Little-endian immediates
aliases: endian immediate byte order backwards float bytes
encodings: least significant byte first
summary: Multi-byte numbers are stored backwards.
example: mov eax, 0x12345678
bytes: B8 78 56 34 12
see: Displacements and immediates

### Details
x86 stores the **least significant byte first**:

```text
value         bytes
100 (0x64)    64 00 00 00                  (32-bit)
0x12345678    78 56 34 12
-1            FF FF FF FF
-2            FE FF FF FF
1.0f          00 00 80 3F                  (float 0x3F800000)
100.0f        00 00 C8 42                  (float 0x42C80000)
1.0           00 00 00 00 00 00 F0 3F      (double 0x3FF0000000000000)
```

The same goes for displacements, branch offsets and every value in memory, which is why a scan for the 4-byte value 100 searches for `64 00 00 00`.
