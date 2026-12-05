---
category: Internals
blurb: Byte-level detail of detours, caves, thunks and dispatch, for when you want to know exactly what runs.
---

## Detours and trampolines
keywords: detour trampoline cave stolen bytes relocate jmp rel32 dispatch slot layout
summary: What x90 writes at a hooked instruction and in its code cave.
see: What happens at a hooked instruction, Detour errors, Relative jump maths

### Details
**At the hooked address** x90 writes a jump to a code cave:

```text
E9 xx xx xx xx                 jmp rel32      when the cave is within +-2 GB (the usual case)
FF 25 00 00 00 00 <8 bytes>    jmp [rip+0]    otherwise: 14 bytes, absolute
```

The jump overwrites whole instructions: x90 decodes forward until it has covered at least 5 (or 14) bytes, and pads the rest with `90` (nop). Those *stolen* instructions are copied into the cave.

**The cave** (allocated near the code, so `E9` reaches it):

```text
cave+0x00  FF 25 02 00 00 00      jmp [rip+2]   -> the address in the slot below
cave+0x06  CC CC                  padding
cave+0x08  <8-byte slot>          where the dispatch goes: your thunk, or the trampoline
cave+0x10  <stolen instructions>  relocated: the TRAMPOLINE starts here
           E9 / FF 25 ...         jump back to the instruction after the stolen bytes
```

Relocating the stolen instructions keeps them correct at their new address:

```text
RIP-relative operands ([rip+X])  the displacement is recomputed for the new address
jmp / call / jcc rel32           the offset is recomputed to reach the same target
jcc / jmp rel8 (2 bytes)         refused: a short jump can't reach back from the cave
an x90 absolute jump / call      copied as is (it holds an absolute address)
```

If the last stolen instruction is a `jmp` or `ret`, no jump back is needed.

**Switching builds** is one aligned 8-byte write to the slot, so a thread passing through the dispatch sees either the old target or the new one, never half of each. Until a build publishes its thunk the slot points at the trampoline: the game runs normally.

**Removing** a HOOK first points the slot back at the trampoline, then restores the original bytes. Before the restore, x90 suspends the game's threads and checks that none is executing *inside* the patched bytes (past their first byte); if one is, it resumes them, waits a millisecond and tries again (up to 20 times). The cave is left allocated, because a thread may still be inside it.

## What happens at a hooked instruction
keywords: thunk dispatch save registers flags rbp alignment action skip return trampoline flow
summary: The full path from the game's instruction, through your HOOK, and back.
see: Detours and trampolines, Context layout, The shield (crash protection)

### Details
1. The game reaches the hooked address and executes the `jmp` to the cave.
2. The cave's `jmp [rip+2]` goes to the address in the slot: this build's **thunk** for the HOOK.
3. The thunk (machine code your DLL generates at load) builds a `Context` on the stack:

```text
push rbp ; mov rbp, rsp        a frame, so the original rsp is always rbp+8
pushfq                         save the flags first, before anything changes them
and rsp, -16 ; sub rsp, N      align to 16 (the hook can be mid-function) and reserve
                               32 bytes of shadow space + the Context
mov [ctx.reg], reg  x14        every general register except rsp/rbp
ctx.rbp = [rbp] ; ctx.rsp = rbp+8 ; ctx.rflags = [rbp-8] ; ctx.action = 0
movups [ctx.xmm[i]], xmmi x16  all 16 SSE registers, full 128 bits
mov ecx, site ; lea rdx, ctx ; call memhook_Dispatch
```

4. `memhook_Dispatch(site, &ctx)` counts the hit, checks the HOOK is still on and that there is 16 KB of stack, copies the context, and calls your block under the guard. Afterwards it:
   - restores the copy if your code failed;
   - forces `ctx.rsp` back to its real value (read-only);
   - turns a Skip on a stack-moving instruction back into a normal run (with a message);
   - checks a Return is at a function's entry, or undoes the whole hit (with a message).
5. The thunk loads every register back from the context (xmm first, then the general registers), decides by `ctx.action` **before** touching the flags (`cmp` sets flags, but the decision is made on the saved copy), then restores the flags last with `push ; popfq`, restores `rax`, and leaves the frame:

```text
action 0 (run)      jmp [rip+0] -> the trampoline: the hooked instruction, the rest of the
                    stolen ones, then back into the game
action 1 (Skip)     jmp [rip+0] -> the trampoline just past the hooked instruction (or, if
                    it was the only one stolen, the game code right after the patch)
action 2 (Return)   ret: pops the return address the game's caller pushed
```

Nothing of the thunk is left on the stack when the game continues: `rsp` and every register are exactly what the game had, apart from your edits.

### Notes
The thunk uses `rbp` as its frame pointer and puts the game's `rbp` back from the context, so `ctx.rbp` edits reach the game like any other register.

## Shared memory and channels
keywords: shared memory block ipc channel mapping name keep store gui watch log
summary: How x90 and your DLL talk: one shared block per script.
see: Script lifetime and headless mode, Keep<T>("name")

### Details
Each script has a *channel* number, and each channel a named shared-memory block in the game's session:

```text
Scripts window, first tab      channel 0
Scripts window, tab N          channel 0x40000000 + N     (hooks-N.cpp)
cheat-table C++ scripts        their own numbers          (MEMHOOK_CHANNEL)
```

The block holds:

```text
sites[16]        address text, address, trampoline, skip target, flags, cave, original bytes
thunks[16]       written by the DLL: where each site's slot should point
hits[16]         hit counters (the numbers next to each HOOK)
log (64 KB)      Print() output, drained by x90 every frame
watches[32]      Watch() rows
gui[48]          Script GUI controls
args, runGen     the OnRun request and its acknowledgement
loadGen, ready   which build is live; a newer build bumps loadGen and the old one retires
```

Because the block and the Keep store are named per process and channel, a script that outlives x90 is found again by the next x90 that attaches.
