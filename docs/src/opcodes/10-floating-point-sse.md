---
category: Floating point (SSE)
---

## movss
encodings: F3 0F 10 /r (load)  F3 0F 11 /r (store)
summary: Move a single float.
example: movss xmm0, dword ptr [rcx+0x20]
bytes: F3 0F 10 41 20
see: movsd (SSE), addss / addsd, ctx.xmm[], SSE prefixes and suffixes

### Details
Loads or stores a 32-bit float through the low lane of an XMM register. Games keep positions, health and speeds as floats, so these are the loads and stores you find with 'what accesses'.

### Pseudocode
```c
dst.f[0] = src.f[0];   // loaded from memory: the other lanes = 0
```

### Tip
The store form (F3 0F 11) writing a float field can be NOPed (5 bytes here: 0F 1F 44 00 00) to freeze it.

### Load, store, register
```text
F3 0F 10 /r   movss xmm, xmm/m32     load (memory form zeroes lanes 1-3; register form keeps them)
F3 0F 11 /r   movss xmm/m32, xmm     store
```
A `movss [rcx+0x20], xmm0` is the float version of "what writes this address": NOP it (5 bytes for that operand) to freeze the value, or hook it and change `ctx.xmm[0].f`.

## movsd (SSE)
ext: SSE2
aliases: movsd
encodings: F2 0F 10 /r (load)  F2 0F 11 /r (store)
summary: Move a double.
example: movsd xmm0, qword ptr [rcx+0x28]
bytes: F2 0F 10 41 28
see: movss, ctx.xmm[], SSE prefixes and suffixes

### Details
The 64-bit floating point version of movss. Not the same as the string movsd (A5).

### Pseudocode
```c
dst.d[0] = src.d[0];
```

## movaps / movups
aliases: movaps movups movapd movupd movdqa movdqu
encodings: 0F 28 /r  0F 29 /r  0F 10 /r  0F 11 /r
summary: Move 16 bytes (four floats).
example: movaps xmm1, xmm0
bytes: 0F 28 C8

### Details
Copies a whole XMM register. aps requires 16-byte aligned memory (else it crashes); ups does not. Compilers use these to copy vectors, matrices and small structs.

### Pseudocode
```c
dst128 = src128;   // aps needs a 16-byte aligned address
```

## addss / addsd
aliases: addss addsd addps addpd
encodings: F3 0F 58 /r  F2 0F 58 /r  0F 58 /r  66 0F 58 /r
summary: Add floats.
example: addss xmm0, xmm1
bytes: F3 0F 58 C1
see: subss / subsd, mulss / mulsd, Change a float

### Details
ss = one float, sd = one double, ps = four floats, pd = two doubles.

### Pseudocode
```c
dst.f[0] = dst.f[0] + src.f[0];   // sd: .d[0]
```

## subss / subsd
aliases: subss subsd subps subpd
encodings: F3 0F 5C /r  F2 0F 5C /r  0F 5C /r
summary: Subtract floats.
example: subss xmm0, xmm1
bytes: F3 0F 5C C1

### Details
Float damage, stamina drain and timers usually end in a subss followed by a movss store.

### Pseudocode
```c
dst.f[0] = dst.f[0] - src.f[0];
```

### Tip
NOP the store after the subss rather than the subss itself, so the register stays consistent.

## mulss / mulsd
aliases: mulss mulsd mulps mulpd
encodings: F3 0F 59 /r  F2 0F 59 /r  0F 59 /r
summary: Multiply floats.
example: mulss xmm0, xmm1
bytes: F3 0F 59 C1
see: divss / divsd, Change a float

### Details
Scaling: speed * deltaTime, damage * multiplier.

### Pseudocode
```c
dst.f[0] = dst.f[0] * src.f[0];
```

### Tip
A multiplier read from a constant (mulss xmm0, [rip+disp]) can be changed by editing that constant in memory.

## divss / divsd
aliases: divss divsd divps divpd
encodings: F3 0F 5E /r  F2 0F 5E /r  0F 5E /r
summary: Divide floats.
example: divss xmm0, xmm1
bytes: F3 0F 5E C1

### Pseudocode
```c
dst.f[0] = dst.f[0] / src.f[0];
```

## sqrtss / sqrtsd
aliases: sqrtss sqrtsd sqrtps
encodings: F3 0F 51 /r  F2 0F 51 /r  0F 51 /r
summary: Square root.
example: sqrtss xmm0, xmm0
bytes: F3 0F 51 C0

### Details
Usually part of a distance or vector-length calculation: sqrt(x*x + y*y + z*z).

### Pseudocode
```c
dst.f[0] = sqrt(src.f[0]);
```

## minss / maxss
aliases: minss maxss minsd maxsd minps maxps
encodings: F3 0F 5D /r  F3 0F 5F /r
summary: Minimum / maximum.
example: minss xmm0, xmm1
bytes: F3 0F 5D C1

### Details
Clamping, for example health = min(health, maxHealth).

### Pseudocode
```c
dst.f[0] = min(dst.f[0], src.f[0]);   // maxss: max
```

### Tip
Swapping a minss for a maxss (5D to 5F) turns a cap into a floor.

## cvtsi2ss / cvtsi2sd
aliases: cvtsi2ss cvtsi2sd
encodings: F3 0F 2A /r  F2 0F 2A /r
summary: Convert an integer to a float / double.
example: cvtsi2ss xmm0, eax
bytes: F3 0F 2A C0
see: cvttss2si / cvttsd2si

### Pseudocode
```c
dst.f[0] = (float)src_int;   // sd: (double)
```

## cvttss2si / cvttsd2si
aliases: cvttss2si cvttsd2si cvtss2si
encodings: F3 0F 2C /r  F2 0F 2C /r
summary: Convert a float to an integer, truncating.
example: cvttss2si eax, xmm0
bytes: F3 0F 2C C0
see: cvtsi2ss / cvtsi2sd, roundss / roundsd

### Details
This is what (int)someFloat compiles to. The non-t versions round instead.

### Pseudocode
```c
dst_int = (int)src.f[0];   // truncates toward zero
```

## cvtss2sd / cvtsd2ss
aliases: cvtss2sd cvtsd2ss
encodings: F3 0F 5A /r  F2 0F 5A /r
summary: Convert between float and double.
example: cvtss2sd xmm0, xmm0
bytes: F3 0F 5A C0

### Pseudocode
```c
dst.d[0] = (double)src.f[0];   // sd2ss: dst.f[0] = (float)src.d[0];
```

## xorps / andps / orps
aliases: xorps andps orps xorpd andpd pxor pand por
encodings: 0F 57 /r  0F 54 /r  0F 56 /r  66 0F EF /r (pxor)
summary: Bitwise operations on XMM registers.
example: xorps xmm0, xmm0
bytes: 0F 57 C0
see: xor, Compiler patterns

### Details
xorps xmm0, xmm0 zeroes a register (0.0f). xorps with a sign-bit mask negates floats; andps with the inverse mask is fabs().

### Pseudocode
```c
dst128 = dst128 ^ src128;   // & |    xorps x, x = 0.0
```

## shufps / unpcklps
aliases: shufps unpcklps unpckhps pshufd
encodings: 0F C6 /r ib  0F 14 /r  66 0F 70 /r ib
summary: Rearrange lanes in an XMM register.
example: shufps xmm0, xmm0, 0x0
bytes: 0F C6 C0 00

### Details
Moves floats between the four lanes, typically to build or split vectors (x, y, z, w).

### Pseudocode
```c
dst.f[i] = lanes picked from dst and src by the immediate
```

## cmpss / cmpsd
ext: SSE SSE2
aliases: cmpeqss cmpltss cmpless cmpneqss cmpss cmpsd cmpps
encodings: F3 0F C2 /r ib  F2 0F C2 /r ib
summary: Compare floats into a bit mask.
example: cmpss xmm1, xmm0, 1   (cmpltss: predicate 1 = less than)
bytes: F3 0F C2 C8 01

### Details
Unlike comiss, it writes no flags: the low lane becomes all ones (true) or all zeros (false), chosen by the immediate predicate (0 eq, 1 lt, 2 le, 4 neq, 5 nlt, 6 nle). The mask is then used with andps / andnps / blendvps to pick a value without branching.

### Pseudocode
```c
dst.u[0] = compare(dst.f[0], src.f[0]) ? 0xFFFFFFFF : 0;
```

### Tip
Branchless min / clamp code. Changing the predicate byte (the last one) flips the comparison.

## roundss / roundsd
aliases: roundss roundsd roundps floor ceil trunc
encodings: 66 0F 3A 0A /r ib  66 0F 3A 0B /r ib
summary: Round a float to a whole number, kept as a float.
example: roundss xmm0, xmm0, 0x9
bytes: 66 0F 3A 0A C0 09

### Details
The immediate picks the rounding: 0 nearest, 1 down (floor), 2 up (ceil), 3 toward zero (trunc). std::floor / ceil / trunc compile to this with SSE4.1.

### Pseudocode
```c
dst.f[0] = round(src.f[0], mode);   // 1 floor, 2 ceil, 3 trunc
```

## paddd / psubd / pmulld
aliases: paddb paddw paddd paddq psubb psubw psubd psubq pmulld pmullw pand por pxor
encodings: 66 0F FE /r (paddd)  66 0F FA /r (psubd)  66 0F 38 40 /r (pmulld)
summary: Integer maths on 4 ints (or 16 bytes, 8 shorts, 2 int64s) at once.
example: paddd xmm0, xmm1
bytes: 66 0F FE C1

### Details
Each lane is added, subtracted or multiplied independently. b / w / d / q in the name is the lane size (8 / 16 / 32 / 64 bits). Auto-vectorised loops over int arrays turn into these.

### Pseudocode
```c
for (i = 0; i < 4; i++) dst.i[i] = dst.i[i] + src.i[i];
```

### Tip
If a value changes inside such a loop, all its neighbours in the array change with it. Hook before the loop or change the source array instead.

