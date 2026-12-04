---
category: Compare & test
---

## cmp
encodings: 38-3D  80 /7 ib  81 /7 id  83 /7 ib
flags: OF SF ZF AF CF PF
summary: Compare two values (subtract and keep only the flags).
example: cmp eax, 0x64
bytes: 83 F8 64
see: test, Condition codes, ucomiss / comiss, ctx.rflags

### Details
Computes dest - src, sets the flags and throws the result away. The next instruction is almost always a jcc, setcc or cmovcc that reads those flags. Signed comparisons use jl/jg/jle/jge; unsigned use jb/ja/jbe/jae.

### Pseudocode
```c
flags = dst - src;   // the result is thrown away
```

### Tip
Change the immediate to move a threshold (level cap, price check), or patch the jump that follows instead.

### Reading a compare
After `cmp a, b` the flags describe `a - b`. Pick the jump by the type:
```text
cmp eax, 0x64 ; jl  ->  if ((int)eax < 100)
cmp eax, 0x64 ; jb  ->  if ((unsigned)eax < 100)
cmp [rcx+0x18], 0 ; jle  ->  if (this->hp <= 0)
cmp rax, rdx ; jae  ->  bounds check: index >= size (catches negative too)
```

## test
encodings: 84 /r  85 /r  A8 ib  A9 id  F6 /0 ib  F7 /0 id
flags: SF ZF PF set from the result; OF CF cleared; AF undefined
summary: AND two values and keep only the flags.
example: test eax, eax
bytes: 85 C0
see: cmp, and, Condition codes

### Details
test eax, eax is how compilers check for zero or a null pointer (then je/jne). test al, 1 checks a single bit, such as a bool.

### Pseudocode
```c
flags = dst & src;   // the result is thrown away
```

### Tip
test eax, eax / je skip guards an 'if (ptr)' or 'if (alive)': force or remove the je to change the outcome.

### Common shapes
```text
85 C0        test eax, eax       zero / non-zero (then je / jne)
48 85 C0     test rax, rax       null pointer check
84 C0        test al, al         a bool returned in al
A8 01        test al, 1          bit 0
F6 41 08 04  test byte ptr [rcx+8], 4   a flag bit in a field
```

## ucomiss / comiss
aliases: ucomiss comiss ucomisd comisd
encodings: 0F 2E /r (ucomiss)  0F 2F /r (comiss)  66 0F 2E /r (ucomisd)  66 0F 2F /r (comisd)
flags: ZF PF CF (OF SF AF cleared)
summary: Compare floats and set the integer flags.
example: ucomiss xmm0, xmm1
bytes: 0F 2E C1
see: cmp, Condition codes, cmpss / cmpsd

### Details
Compares the low float (ss) or double (sd) of two XMM operands and sets ZF, PF and CF like an unsigned compare, so the branches that follow are ja/jb/jae/jbe. PF = 1 means one side was NaN.

### Pseudocode
```c
ZF PF CF = compare(a, b);   // read like unsigned: jb less, ja greater, jp NaN
```

### Tip
Float checks such as 'if (health <= 0.0f)' compile to ucomiss/comiss followed by jbe or jae.

