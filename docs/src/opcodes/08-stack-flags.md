---
category: Stack & flags
---

## push
encodings: 50+r  FF /6  6A ib  68 id
summary: Push a value onto the stack.
example: push rbx
bytes: 53
see: pop, Find a function's start, Skip refused

### Details
Decrements rsp by 8 (esp by 4) and stores the value. Function prologues push the non-volatile registers they use (rbx, rbp, rdi, rsi, r12-r15); 32-bit code also pushes arguments.

### Pseudocode
```c
rsp = rsp - 8; [rsp] = src;
```

### Stack effect
`push` subtracts 8 from rsp, then stores. In 64-bit code it always pushes 8 bytes (66 for 2 bytes; there is no 4-byte push). `push imm8` (6A) and `push imm32` (68) sign-extend to 8 bytes.

A C++ hook refuses `ctx.Skip()` on push and pop: the stack would be off by 8 for the rest of the function.

## pop
encodings: 58+r  8F /0
summary: Pop a value off the stack.
example: pop rbx
bytes: 5B
see: push, ret

### Details
Loads from [rsp] and adds 8 (4). Epilogues pop saved registers in reverse order before ret.

### Pseudocode
```c
dst = [rsp]; rsp = rsp + 8;
```

## enter / leave
aliases: enter leave
encodings: C8 iw ib  C9
summary: Set up / tear down a stack frame.
example: leave
bytes: C9

### Details
leave is mov rsp, rbp then pop rbp, undoing push rbp / mov rbp, rsp. enter does the setup but is slow and rarely emitted.

### Pseudocode
```c
leave:  rsp = rbp; rbp = pop();
```

## pushf / popf
aliases: pushfq popfq pushfd popfd
encodings: 9C  9D
flags: popf writes all flags
summary: Save / restore the flags register.
example: pushfq
bytes: 9C
see: ctx.rflags, Flags in depth

### Details
Copies rflags to or from the stack. Hooks and code caves use pushfq / popfq to preserve flags around injected code.

### Pseudocode
```c
push(rflags);   // popf: rflags = pop();
```

### Tip
In a cave, wrap code that changes flags with pushfq ... popfq if the original code tests flags right after the hook.

## clc / stc / cmc
aliases: clc stc cmc
encodings: F8  F9  F5
flags: CF
summary: Clear / set / complement the carry flag.
example: stc
bytes: F9

### Details
Direct control of CF; some routines return success or failure in CF.

### Pseudocode
```c
CF = 0;   // stc: CF = 1;  cmc: CF = !CF;
```

## cld / std
aliases: cld std
encodings: FC  FD
flags: DF
summary: Clear / set the direction flag.
example: cld
bytes: FC

### Details
DF controls whether string instructions (movs, stos ...) walk forward (cld) or backward (std). The Windows ABI requires DF = 0 on function entry and exit.

### Pseudocode
```c
DF = 0;   // std: DF = 1 (string ops count down)
```

## lahf / sahf
aliases: lahf sahf
encodings: 9F  9E
flags: sahf writes SF ZF AF PF CF
summary: Copy flags to / from ah.
example: lahf
bytes: 9F

### Details
Moves SF ZF AF PF CF between the flags and ah. Mostly seen in old x87 floating point code.

### Pseudocode
```c
ah = flags & 0xFF;   // sahf: the other way
```

