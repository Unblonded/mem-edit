---
category: System & misc
---

## nop
encodings: 90  0F 1F /0 (multi-byte)
summary: Do nothing.
example: nop dword ptr [rax+rax*1+0x0]
bytes: 0F 1F 44 00 00
see: NOP widths, Never jump

### Details
90 is one byte. 0F 1F /0 is a family of longer NOPs that compilers use to align code and that patchers use to erase an instruction in one piece (see Modding recipes > NOP widths).

### Pseudocode
```c
;   // nothing
```

### Tip
Prefer one multi-byte NOP over several 90s: the disassembly stays clean and it is a single instruction.

### Why nops exist in compiled code
- **Alignment** before loop starts and function entries (multi-byte `0F 1F` forms).
- **Hot-patch space**: some functions start with `mov edi, edi` (8B FF) or a 2-byte nop so a jump can be written atomically.
- **After calls** in some code: a `nop` after a `call` marks a call site for the unwinder.

When you NOP code yourself, use the forms from [[NOP widths]] so one instruction covers the gap.

## int3
encodings: CC
summary: Breakpoint.
example: int3
bytes: CC
see: ud2, NOP widths

### Details
Raises a breakpoint exception; debuggers write CC to set software breakpoints. Compilers pad the gaps between functions with CC, so a run of CCs marks where a function ends and the next begins.

### Pseudocode
```c
breakpoint();   // the debugger stops here
```

### Tip
If code you patched shows CC where an instruction should be, a debugger may have a breakpoint there.

## int
encodings: CD ib
summary: Software interrupt.
example: int 0x29
bytes: CD 29

### Details
int 0x2E and int 0x80 were old system-call gates; int 0x29 is __fastfail (instant termination), often after a security check fails.

### Pseudocode
```c
interrupt(n);
```

## ud2
encodings: 0F 0B
summary: Undefined instruction: always crashes.
example: ud2
bytes: 0F 0B

### Details
Deliberately raises #UD. Compilers place it after code that must not be reached (unreachable switch cases, failed asserts).

### Pseudocode
```c
raise(invalid_opcode);
```

## hlt
encodings: F4
summary: Halt.
example: hlt
bytes: F4

### Details
Privileged; in user mode it simply crashes. Seen in kernel idle loops.

### Pseudocode
```c
halt();   // kernel only
```

## syscall
aliases: sysenter
encodings: 0F 05  0F 34
summary: Call the kernel.
example: syscall
bytes: 0F 05
see: int, cpuid

### Details
Enters the operating system with the call number in eax. In Windows user code it lives inside ntdll's Nt* stubs: mov r10, rcx / mov eax, N / syscall. A syscall elsewhere in a game usually means anti-cheat or DRM making direct calls.

### Pseudocode
```c
kernel_call(rax, r10, rdx, r8, r9);
```

## cpuid
encodings: 0F A2
summary: Query the processor.
example: cpuid
bytes: 0F A2

### Details
Returns CPU vendor and feature bits in eax..edx. Also used by anti-debug and virtual machine checks.

### Pseudocode
```c
eax, ebx, ecx, edx = cpu_info(eax, ecx);
```

## rdtsc
aliases: rdtscp
encodings: 0F 31  0F 01 F9
summary: Read the time-stamp counter.
example: rdtsc
bytes: 0F 31

### Details
Puts the CPU cycle counter in edx:eax. Used for timing, and by anti-debug code that measures how long a stretch of code took (a breakpoint makes it far longer).

### Pseudocode
```c
edx:eax = cpu_cycle_counter;
```

## pause
encodings: F3 90
summary: Spin-wait hint.
example: pause
bytes: F3 90

### Details
A NOP that tells the CPU it is in a spin loop waiting for a lock.

### Pseudocode
```c
spin_wait_hint();
```

## endbr64
aliases: endbr32
encodings: F3 0F 1E FA  F3 0F 1E FB
summary: Indirect branch target marker (CET).
example: endbr64
bytes: F3 0F 1E FA
see: Find a function's start

### Details
Marks a valid target for indirect jumps and calls under Control-flow Enforcement. On CPUs without CET it is a NOP. Often the first instruction of a function.

### Pseudocode
```c
;   // marks a valid indirect-branch target (CET)
```

### Tip
Hook after an endbr64, not over it, if the game has CET enabled.

## lock
encodings: F0
summary: Make the next read-modify-write atomic.
example: lock inc dword ptr [rcx]
bytes: F0 FF 01
zydis: none
see: xadd, cmpxchg, Legacy prefixes

### Details
A prefix for add, sub, inc, dec, xadd, cmpxchg, and so on with a memory operand, so other threads can't interleave. Reference counts and thread-safe counters use it.

### Pseudocode
```c
the next read-modify-write of memory happens atomically
```

## mfence / lfence / sfence
aliases: mfence lfence sfence
encodings: 0F AE F0  0F AE E8  0F AE F8
summary: Memory ordering barriers.
example: mfence
bytes: 0F AE F0

### Details
Stop loads and/or stores being reordered across them. lfence also appears as a speculation barrier (Spectre mitigations).

### Pseudocode
```c
wait until earlier memory accesses are done
```

## prefetch
aliases: prefetcht0 prefetcht1 prefetcht2 prefetchnta
encodings: 0F 18 /1 /2 /3 /0
summary: Hint that memory will be needed soon.
example: prefetcht0 byte ptr [rcx]
bytes: 0F 18 09

### Details
Brings a cache line closer without changing anything visible. Safe to NOP.

### Pseudocode
```c
load the cache line at [src] early; no visible effect
```

