---
category: Strings
---

## rep
aliases: repe repz repne repnz
encodings: F3 (rep / repe)  F2 (repne)
summary: Repeat the following string instruction rcx times.
example: rep movsb
bytes: F3 A4
zydis: none
see: movs, stos, Legacy prefixes

### Details
rep movs is an inline memcpy, rep stos an inline memset. repe / repne also stop early on a compare result (cmps, scas). On SSE instructions F3 and F2 are not repeats but part of the opcode (F3 = ss, F2 = sd).

### Pseudocode
```c
while (rcx != 0) { string op; rcx = rcx - 1; }
```

## movs
aliases: movsb movsw movsd movsq
encodings: A4 (byte)  A5 (word/dword/qword)
summary: Copy from [rsi] to [rdi] and advance both.
example: rep movsb
bytes: F3 A4
zydis: movsb movsw movsd movsq
ext: BASE

### Details
With rep it copies rcx elements: memcpy. Note movsd here is the string move, not the SSE double move (F2 0F 10).

### Pseudocode
```c
[rdi] = [rsi]; rsi += size; rdi += size;
```

## stos
aliases: stosb stosw stosd stosq
encodings: AA (byte)  AB (word/dword/qword)
summary: Store al/ax/eax/rax to [rdi] and advance.
example: rep stosb
bytes: F3 AA
zydis: stosb stosw stosd stosq

### Details
With rep it fills rcx elements: memset. rep stosd with eax = 0 clears a struct.

### Pseudocode
```c
[rdi] = al / ax / eax / rax; rdi += size;
```

## lods
aliases: lodsb lodsw lodsd lodsq
encodings: AC  AD
summary: Load from [rsi] into al/ax/eax/rax and advance.
example: lodsb
bytes: AC
zydis: lodsb lodsw lodsd lodsq

### Details
Steps through a buffer one element at a time; rarely used with rep.

### Pseudocode
```c
al / ax / eax / rax = [rsi]; rsi += size;
```

## scas
aliases: scasb scasw scasd scasq
encodings: AE  AF
flags: OF SF ZF AF CF PF
summary: Compare al/ax/eax/rax with [rdi] and advance.
example: repne scasb
bytes: F2 AE
zydis: scasb scasw scasd scasq

### Details
repne scasb with al = 0 finds a string's terminator: an inline strlen.

### Pseudocode
```c
flags = al / ax / eax / rax - [rdi]; rdi += size;
```

## cmps
aliases: cmpsb cmpsw cmpsd cmpsq
encodings: A6  A7
flags: OF SF ZF AF CF PF
summary: Compare [rsi] with [rdi] and advance both.
example: repe cmpsb
bytes: F3 A6
zydis: cmpsb cmpsw cmpsd cmpsq
ext: BASE

### Details
repe cmpsb compares two buffers until they differ: memcmp.

### Pseudocode
```c
flags = [rsi] - [rdi]; rsi += size; rdi += size;
```

