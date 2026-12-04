---
category: Shifts & rotates
---

## shl / sal
aliases: shl sal
encodings: D0 /4  D1 /4 (by 1)  D2 /4  D3 /4 (by cl)  C0 /4 ib  C1 /4 ib
flags: CF OF SF ZF PF
summary: Shift left.
example: shl eax, 0x4
bytes: C1 E0 04
zydis: shl

### Details
Moves bits toward the top, filling with zeros; each step multiplies by 2. The last bit shifted out goes to CF. sal is the same instruction.

### Pseudocode
```c
dst = dst << n;   // CF = the last bit shifted out
```

## shr
encodings: D0 /5  D1 /5  D2 /5  D3 /5  C0 /5 ib  C1 /5 ib
flags: CF OF SF ZF PF
summary: Logical shift right.
example: shr eax, 1
bytes: D1 E8

### Details
Moves bits toward the bottom, filling with zeros: unsigned divide by a power of two.

### Pseudocode
```c
dst = (unsigned)dst >> n;
```

## sar
encodings: D0 /7  D1 /7  D2 /7  D3 /7  C0 /7 ib  C1 /7 ib
flags: CF OF SF ZF PF
summary: Arithmetic shift right.
example: sar eax, 0x1F
bytes: C1 F8 1F

### Details
Like shr but copies the sign bit in from the top, so it divides signed values (rounding toward minus infinity). sar eax, 31 gives 0 or -1 depending on the sign.

### Pseudocode
```c
dst = (signed)dst >> n;   // keeps the sign
```

## rol / ror
aliases: rol ror
encodings: D0-D3 /0 /1  C0 /0 /1 ib  C1 /0 /1 ib
flags: CF OF
summary: Rotate left / right.
example: rol eax, 0x8
bytes: C1 C0 08

### Details
Bits shifted out of one end come back in the other. Common in hashes, checksums and decryption routines.

### Pseudocode
```c
dst = rotate_left(dst, n);   // ror: rotate_right
```

## rcl / rcr
aliases: rcl rcr
encodings: D0-D3 /2 /3  C0 /2 /3 ib  C1 /2 /3 ib
flags: CF OF
summary: Rotate through carry.
example: rcl eax, 1
bytes: D1 D0

### Details
Rotates with CF as an extra 33rd (65th) bit. Rare outside multi-word arithmetic.

### Pseudocode
```c
rotate with CF as an extra bit on the end
```

## shld / shrd
aliases: shld shrd
encodings: 0F A4 /r ib  0F A5 /r (cl)  0F AC /r ib  0F AD /r (cl)
flags: CF SF ZF PF (OF undefined)
summary: Double-precision shift.
example: shld eax, ecx, 0x4
bytes: 0F A4 C8 04

### Details
Shifts the destination while feeding in bits from a second register, used to shift values wider than one register.

### Pseudocode
```c
dst = (dst << n) | (src >> (bits - n));   // shrd the other way
```

