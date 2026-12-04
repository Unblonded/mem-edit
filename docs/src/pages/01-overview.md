---
id: overview
section: Guide
summary: What this documentation covers and how to find your way around it.
---
# x90 documentation

This is the reference for x90's two deepest tools:

- **[[How C++ hooks work|C++ Hooks]]**: write C++ that runs inside the game at any instruction you pick, with every register in your hands. Start with [[Your first hook]], keep [[memhook.h at a glance]] open, and look things up in [[Exceptions in your code|Troubleshooting]] when something goes wrong.
- **[[Instruction layout|The x86-64 opcode reference]]**: every instruction you meet while modding, with its encodings, every operand form (generated and checked with the Zydis encoder), which flags it reads and writes, pseudocode and modding tips. The [[Instruction layout|Encoding]] chapter explains the bytes; [[NOP widths|Modding recipes]] turn that into patches.

The same content is built into x90 (F1 in the C++ Hooks window, and the Opcodes window). When x90 is online it fetches the newest version of these pages, so the in-app guide and this site stay identical.

## Reading the reference

```text
summary       one line: what it does
encodings     the opcode bytes, in Intel's notation (see Opcode notation)
forms         every operand combination, with real encoded bytes and length
flags         T = tested (read), M = modified, 0 / 1 = always cleared / set, U = undefined
pseudocode    the operation in C-like terms
tip           how modders use it
```

## Conventions

- Assembly is **Intel syntax**, destination first: `mov eax, [rcx+0x24]` loads *into* eax.
- Numbers in assembly and byte strings are hex. In address expressions they're hex too, unless written `#123`.
- `game.exe+1A2B30` means "the module game.exe's base address plus 0x1A2B30".
- Byte strings are shown as they are in memory: `8B 41 24`.
