---
category: Logic & bits
---

## and
encodings: 20-25  80 /4  81 /4  83 /4
flags: SF ZF PF set from the result; OF CF cleared; AF undefined
summary: Bitwise AND.
example: and ecx, 0xF
bytes: 83 E1 0F
see: or, xor, test

### Details
Keeps only the bits set in both operands: masking flags, aligning (and rsp, -16) and taking a remainder by a power of two (and eax, 0xF is eax % 16).

### Pseudocode
```c
dst = dst & src;
```

## or
encodings: 08-0D  80 /1  81 /1  83 /1
flags: SF ZF PF set from the result; OF CF cleared; AF undefined
summary: Bitwise OR.
example: or eax, 0xFFFFFFFF
bytes: 83 C8 FF

### Details
Sets every bit set in either operand, for example turning on a flag bit. or eax, -1 (83 C8 FF) is a short way to load -1.

### Pseudocode
```c
dst = dst | src;
```

## xor
encodings: 30-35  80 /6  81 /6  83 /6
flags: SF ZF PF set from the result; OF CF cleared; AF undefined
summary: Bitwise exclusive OR.
example: xor eax, eax
bytes: 31 C0
see: and, or, xorps / andps / orps

### Details
Flips the bits set in the source. xor eax, eax is the standard way to zero a register (shorter than mov eax, 0 and it also clears flags). Also used for toggles, hashing and simple obfuscation.

### Pseudocode
```c
dst = dst ^ src;   // xor eax, eax = 0
```

### Tip
31 C0 C3 (xor eax, eax / ret) is the shortest 'return 0' patch.

### Idioms
```text
31 C0       xor eax, eax       zero rax (2 bytes, clears flags CF/OF, sets ZF)
45 31 C0    xor r8d, r8d       zero r8
48 31 C8    xor rax, rcx       swap-free tricks, hashing, simple encryption
```
`xor eax, eax` is recognised by the CPU as a zeroing idiom: it doesn't even wait for the old value.

## not
encodings: F6 /2  F7 /2
summary: Flip every bit.
example: not eax
bytes: F7 D0

### Details
One's complement: dest = ~dest. No flags change.

### Pseudocode
```c
dst = ~dst;   // no flags
```

## bt / bts / btr / btc
aliases: bt bts btr btc
encodings: 0F A3 /r  0F AB /r  0F B3 /r  0F BB /r  0F BA /4 /5 /6 /7 ib
flags: CF = the bit (others undefined)
summary: Test (and set / reset / complement) one bit.
example: bt eax, 0x3
bytes: 0F BA E0 03

### Details
Copies the selected bit into CF; bts also sets it, btr clears it, btc flips it. Common for bitfields of flags such as unlocked items or status effects.

### Pseudocode
```c
CF = (dst >> bit) & 1;   // then bts sets it, btr clears it, btc flips it
```

## bsf / bsr
aliases: bsf bsr
encodings: 0F BC /r  0F BD /r
flags: ZF (others undefined)
summary: Find the lowest / highest set bit.
example: bsf eax, ecx
bytes: 0F BC C1

### Details
Writes the index of the first set bit from the bottom (bsf) or top (bsr). ZF = 1 and the destination is undefined when the source is zero.

### Pseudocode
```c
dst = index of the lowest (bsf) / highest (bsr) 1 bit of src;  ZF = (src == 0);
```

## tzcnt / lzcnt
aliases: tzcnt lzcnt
encodings: F3 0F BC /r  F3 0F BD /r
flags: CF ZF
summary: Count trailing / leading zero bits.
example: tzcnt eax, ecx
bytes: F3 0F BC C1

### Details
Newer replacements for bsf/bsr that are defined for zero (the result is the operand width). The F3 prefix makes the difference; on old CPUs they silently run as bsf/bsr.

### Pseudocode
```c
dst = number of trailing (tz) / leading (lz) zero bits of src;
```

## popcnt
encodings: F3 0F B8 /r
flags: ZF (others cleared)
summary: Count the set bits.
example: popcnt eax, ecx
bytes: F3 0F B8 C1

### Details
Number of 1 bits in the source, for example how many flags in a bitmask are on.

### Pseudocode
```c
dst = number of 1 bits in src;
```

