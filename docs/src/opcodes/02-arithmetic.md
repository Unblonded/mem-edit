---
category: Arithmetic
---

## add
encodings: 00-05  80 /0 ib  81 /0 id  83 /0 ib
flags: OF SF ZF AF CF PF
summary: Add the source to the destination.
example: add dword ptr [rcx+0x24], 0x5
bytes: 83 41 24 05
see: sub, adc, inc, lea, Multiply a value

### Details
dest = dest + src. 83 /0 takes a sign-extended 8-bit immediate (the short, common form); 81 /0 a 32-bit one. 05 id is the short form for eax/rax. CF signals unsigned overflow, OF signed overflow.

### Pseudocode
```c
dst = dst + src;
```

### Tip
Changing the immediate (05 to 64) makes a pickup worth 100 instead of 5. Changing the opcode to sub (83 /5) reverses it.

## sub
encodings: 28-2D  80 /5 ib  81 /5 id  83 /5 ib
flags: OF SF ZF AF CF PF
summary: Subtract the source from the destination.
example: sub dword ptr [rcx+0x24], eax
bytes: 29 41 24
see: add, cmp, sbb, neg, Stop a value from changing

### Details
dest = dest - src, setting flags exactly like cmp does. Damage, ammo use and cooldown timers are usually a sub.

### Pseudocode
```c
dst = dst - src;
```

### Tip
NOP a sub to make something never decrease. Make sure it's the right one with 'Find out what writes', since the same code may also handle enemies.

## adc
encodings: 10-15  80 /2  81 /2  83 /2
flags: OF SF ZF AF CF PF
summary: Add with carry.
example: adc edx, 0x0
bytes: 83 D2 00

### Details
dest = dest + src + CF. Chains additions wider than a register (64-bit math on x86, 128-bit on x64).

### Pseudocode
```c
dst = dst + src + CF;
```

## sbb
encodings: 18-1D  80 /3  81 /3  83 /3
flags: OF SF ZF AF CF PF
summary: Subtract with borrow.
example: sbb eax, eax
bytes: 1B C0

### Details
dest = dest - (src + CF). Besides wide subtraction, compilers use sbb eax, eax to turn the carry flag into 0 or -1 without a branch.

### Pseudocode
```c
dst = dst - (src + CF);
```

## inc
encodings: FE /0  FF /0  (40+r in 32-bit code only)
flags: OF SF ZF AF PF (CF unchanged)
summary: Add one.
example: inc dword ptr [rax]
bytes: FF 00
see: dec, add, Flags in depth

### Details
dest = dest + 1. Unlike add it leaves CF alone. In 64-bit code bytes 40-4F are REX prefixes, so inc always uses FF /0 there.

### Pseudocode
```c
dst = dst + 1;   // CF untouched
```

## dec
encodings: FE /1  FF /1  (48+r in 32-bit code only)
flags: OF SF ZF AF PF (CF unchanged)
summary: Subtract one.
example: dec ecx
bytes: FF C9
see: inc, sub, loop

### Details
dest = dest - 1, leaving CF alone. Loops counting down often end with dec + jnz.

### Pseudocode
```c
dst = dst - 1;   // CF untouched
```

### Tip
A dec on a counter (lives, ammo) can be NOPed with 90 90.

## neg
encodings: F6 /3  F7 /3
flags: OF SF ZF AF CF PF
summary: Negate (two's complement).
example: neg eax
bytes: F7 D8

### Details
dest = 0 - dest. CF is set unless the value was zero.

### Pseudocode
```c
dst = -dst;   CF = (dst != 0);
```

## mul
encodings: F6 /4  F7 /4
flags: OF CF (others undefined)
summary: Unsigned multiply into rdx:rax.
example: mul ecx
bytes: F7 E1

### Details
Multiplies rax (eax, al) by the operand. The double-width result goes into rdx:rax (edx:eax, ax). CF and OF are set when the high half is non-zero.

### Pseudocode
```c
rdx:rax = (unsigned)rax * src;
```

## imul
encodings: F6 /5  F7 /5  0F AF /r  6B /r ib  69 /r id
flags: OF CF (others undefined)
summary: Signed multiply.
example: imul eax, ecx, 0x64
bytes: 6B C1 64
see: mul, idiv, lea, Compiler patterns

### Details
Three forms: one operand (like mul, into rdx:rax), two operands (dest *= src) and three operands (dest = src * imm). The two- and three-operand forms are what compilers emit for ordinary multiplication; the high half is discarded.

### Pseudocode
```c
dst = (signed)a * b;   // one-operand form: rdx:rax = rax * src
```

### Tip
The immediate in 6B /r ib is a multiplier you can change (damage x100, score x2 ...).

### The three forms
```text
F7 /5         imul r/m32          edx:eax = eax * r/m32   (one operand, full result)
0F AF /r      imul r32, r/m32     r32 *= r/m32            (two operands, truncated)
6B /r ib      imul r32, r/m32, imm8    r32 = r/m32 * imm8
69 /r id      imul r32, r/m32, imm32
```
The two- and three-operand forms are how compilers multiply signed *and* unsigned ints (the low half is the same either way). `imul eax, [rcx+0x10], 0x64` is a common "value * 100" you can patch by changing the immediate.

## div
encodings: F6 /6  F7 /6
flags: undefined
summary: Unsigned divide.
example: div ecx
bytes: F7 F1
see: idiv, mul, cwd / cdq / cqo

### Details
Divides rdx:rax by the operand: quotient to rax, remainder to rdx. Dividing by zero or overflowing the quotient raises #DE (a crash).

### Pseudocode
```c
rax = rdx:rax / src;  rdx = rdx:rax % src;   // unsigned, faults on 0
```

## idiv
encodings: F6 /7  F7 /7
flags: undefined
summary: Signed divide.
example: idiv ecx
bytes: F7 F9
see: div, cwd / cdq / cqo, imul

### Details
Like div but signed; preceded by cdq/cqo to sign-extend the dividend. Compilers replace division by a constant with a multiply-and-shift, so an idiv usually means the divisor is a variable.

### Pseudocode
```c
rax = rdx:rax / src;  rdx = rdx:rax % src;   // signed, faults on 0
```

## xadd
encodings: 0F C0 /r  0F C1 /r
flags: OF SF ZF AF CF PF
summary: Exchange and add.
example: lock xadd dword ptr [rcx], eax
bytes: F0 0F C1 01
see: cmpxchg, lock, xchg

### Details
Stores dest + src into dest and the old dest into src. With lock it is an atomic fetch-and-add (reference counts, InterlockedIncrement).

### Pseudocode
```c
tmp = dst; dst = dst + src; src = tmp;
```

## cmpxchg
encodings: 0F B0 /r  0F B1 /r
flags: OF SF ZF AF CF PF
summary: Compare and exchange.
example: lock cmpxchg dword ptr [rcx], edx
bytes: F0 0F B1 11
see: xadd, lock, xchg

### Details
If dest equals eax (rax), dest = src and ZF = 1; otherwise eax = dest and ZF = 0. With lock this is the atomic compare-and-swap behind most lock-free code.

### Pseudocode
```c
if (rax == dst) { ZF = 1; dst = src; } else { ZF = 0; rax = dst; }
```

