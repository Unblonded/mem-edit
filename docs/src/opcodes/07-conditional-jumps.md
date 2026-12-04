---
category: Conditional jumps
---

## jo
encodings: 70 cb (short)  0F 80 cd (near)
summary: Jump if overflow.
example: jo +0x10
bytes: 70 10

### Details
Jumps when OF = 1. It reads a single flag directly, usually after arithmetic rather than cmp. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (OF = 1) rip = target;
```

### Tip
Invert it with jno (71 / 0F 81: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jno
encodings: 71 cb (short)  0F 81 cd (near)
summary: Jump if no overflow.
example: jno +0x10
bytes: 71 10

### Details
Jumps when OF = 0. It reads a single flag directly, usually after arithmetic rather than cmp. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (OF = 0) rip = target;
```

### Tip
Invert it with jo (70 / 0F 80: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jb
aliases: jnae jc
encodings: 72 cb (short)  0F 82 cd (near)
summary: Jump if below (unsigned <).
example: jb +0x10
bytes: 72 10
see: jae, jl, Condition codes

### Details
Jumps when CF = 1. This is an UNSIGNED comparison: after cmp a, b it jumps when a is below (unsigned <) b treating both as unsigned. Also used after float compares (ucomiss), pointer and size checks. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (CF = 1) rip = target;
```

### Tip
Invert it with jae (73 / 0F 83: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jae
aliases: jnb jnc
encodings: 73 cb (short)  0F 83 cd (near)
summary: Jump if above or equal (unsigned >=).
example: jae +0x10
bytes: 73 10
zydis: jnb

### Details
Jumps when CF = 0. This is an UNSIGNED comparison: after cmp a, b it jumps when a is above or equal (unsigned >=) b treating both as unsigned. Also used after float compares (ucomiss), pointer and size checks. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (CF = 0) rip = target;
```

### Tip
Invert it with jb (72 / 0F 82: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## je
aliases: jz
encodings: 74 cb (short)  0F 84 cd (near)
summary: Jump if equal / zero.
example: je +0x10
bytes: 74 10
zydis: jz
see: jne, test, cmp, Invert a condition

### Details
Jumps when ZF = 1. After cmp it means the operands were equal (or, for jne, different); after test eax, eax it means the value was zero (non-zero). Works for signed and unsigned alike. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (ZF = 1) rip = target;
```

### Tip
Invert it with jne (75 / 0F 85: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jne
aliases: jnz
encodings: 75 cb (short)  0F 85 cd (near)
summary: Jump if not equal / not zero.
example: jne +0x10
bytes: 75 10
zydis: jnz
see: je, test, cmp, Invert a condition

### Details
Jumps when ZF = 0. After cmp it means the operands were equal (or, for jne, different); after test eax, eax it means the value was zero (non-zero). Works for signed and unsigned alike. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (ZF = 0) rip = target;
```

### Tip
Invert it with je (74 / 0F 84: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jbe
aliases: jna
encodings: 76 cb (short)  0F 86 cd (near)
summary: Jump if below or equal (unsigned <=).
example: jbe +0x10
bytes: 76 10

### Details
Jumps when CF = 1 or ZF = 1. This is an UNSIGNED comparison: after cmp a, b it jumps when a is below or equal (unsigned <=) b treating both as unsigned. Also used after float compares (ucomiss), pointer and size checks. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (CF = 1 or ZF = 1) rip = target;
```

### Tip
Invert it with ja (77 / 0F 87: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## ja
aliases: jnbe
encodings: 77 cb (short)  0F 87 cd (near)
summary: Jump if above (unsigned >).
example: ja +0x10
bytes: 77 10
zydis: jnbe
see: jbe, jg, ucomiss / comiss

### Details
Jumps when CF = 0 and ZF = 0. This is an UNSIGNED comparison: after cmp a, b it jumps when a is above (unsigned >) b treating both as unsigned. Also used after float compares (ucomiss), pointer and size checks. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (CF = 0 and ZF = 0) rip = target;
```

### Tip
Invert it with jbe (76 / 0F 86: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## js
encodings: 78 cb (short)  0F 88 cd (near)
summary: Jump if sign (result negative).
example: js +0x10
bytes: 78 10

### Details
Jumps when SF = 1. It reads a single flag directly, usually after arithmetic rather than cmp. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (SF = 1) rip = target;
```

### Tip
Invert it with jns (79 / 0F 89: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jns
encodings: 79 cb (short)  0F 89 cd (near)
summary: Jump if not sign (result >= 0).
example: jns +0x10
bytes: 79 10

### Details
Jumps when SF = 0. It reads a single flag directly, usually after arithmetic rather than cmp. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (SF = 0) rip = target;
```

### Tip
Invert it with js (78 / 0F 88: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jp
aliases: jpe
encodings: 7A cb (short)  0F 8A cd (near)
summary: Jump if parity even.
example: jp +0x10
bytes: 7A 10

### Details
Jumps when PF = 1. It reads a single flag directly, usually after arithmetic rather than cmp. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (PF = 1) rip = target;
```

### Tip
Invert it with jnp (7B / 0F 8B: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jnp
aliases: jpo
encodings: 7B cb (short)  0F 8B cd (near)
summary: Jump if parity odd.
example: jnp +0x10
bytes: 7B 10

### Details
Jumps when PF = 0. It reads a single flag directly, usually after arithmetic rather than cmp. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (PF = 0) rip = target;
```

### Tip
Invert it with jp (7A / 0F 8A: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jl
aliases: jnge
encodings: 7C cb (short)  0F 8C cd (near)
summary: Jump if less (signed <).
example: jl +0x10
bytes: 7C 10
see: jge, jb, Condition codes

### Details
Jumps when SF != OF. This is a SIGNED comparison: after cmp a, b it jumps when a is less (signed <) b treating both as signed integers. Health, positions and deltas are usually signed. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (SF != OF) rip = target;
```

### Tip
Invert it with jge (7D / 0F 8D: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jge
aliases: jnl
encodings: 7D cb (short)  0F 8D cd (near)
summary: Jump if greater or equal (signed >=).
example: jge +0x10
bytes: 7D 10
zydis: jnl

### Details
Jumps when SF = OF. This is a SIGNED comparison: after cmp a, b it jumps when a is greater or equal (signed >=) b treating both as signed integers. Health, positions and deltas are usually signed. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (SF = OF) rip = target;
```

### Tip
Invert it with jl (7C / 0F 8C: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jle
aliases: jng
encodings: 7E cb (short)  0F 8E cd (near)
summary: Jump if less or equal (signed <=).
example: jle +0x10
bytes: 7E 10

### Details
Jumps when ZF = 1 or SF != OF. This is a SIGNED comparison: after cmp a, b it jumps when a is less or equal (signed <=) b treating both as signed integers. Health, positions and deltas are usually signed. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (ZF = 1 or SF != OF) rip = target;
```

### Tip
Invert it with jg (7F / 0F 8F: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

## jg
aliases: jnle
encodings: 7F cb (short)  0F 8F cd (near)
summary: Jump if greater (signed >).
example: jg +0x10
bytes: 7F 10
zydis: jnle
see: jle, ja, Condition codes

### Details
Jumps when ZF = 0 and SF = OF. This is a SIGNED comparison: after cmp a, b it jumps when a is greater (signed >) b treating both as signed integers. Health, positions and deltas are usually signed. The short form reaches -128..+127 bytes, the near form +-2 GB; both are relative to the end of the jump.

### Pseudocode
```c
if (ZF = 0 and SF = OF) rip = target;
```

### Tip
Invert it with jle (7E / 0F 8E: flip the lowest bit). Always jump: EB; never jump: 66 90 for the short form, 66 0F 1F 44 00 00 for the 6-byte near form.

