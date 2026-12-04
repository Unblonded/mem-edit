---
id: flags
section: x86-64
summary: The status flags in depth: what sets them, what reads them, and the surprises.
---
# Flags in depth

The low bits of `rflags` record facts about the last result. Most arithmetic sets them; conditional jumps, `setcc`, `cmovcc`, `adc`/`sbb` and `pushf` read them.

```text
bit  name  set when
0    CF    carry: an unsigned result didn't fit (add), or a borrow happened (sub, cmp a<b)
2    PF    the LOW BYTE of the result has an even number of 1 bits
4    AF    carry out of bit 3 (BCD arithmetic; ignore it)
6    ZF    the result is zero
7    SF    the result's top bit is 1 (negative, if signed)
8    TF    single-step trap (debuggers)
9    IF    interrupts enabled (always 1 in user mode)
10   DF    direction: string instructions count down (must be 0 at calls)
11   OF    signed overflow: the result's sign is wrong (0x7FFFFFFF + 1)
```

## Who sets what

```text
instruction            CF  OF  ZF  SF  PF   notes
add sub cmp neg        M   M   M   M   M    cmp = sub without storing the result
adc sbb                M   M   M   M   M    also READ CF
inc dec                -   M   M   M   M    CF is left alone (!)
and or xor test        0   0   M   M   M    AF undefined
shl shr sar            M   M*  M   M   M    * OF defined only for 1-bit shifts; count 0 changes nothing
rol ror rcl rcr        M   M*  -   -   -    rcl/rcr also READ CF
mul imul               M   M   U   U   U    CF=OF=1 when the result needed the high half
div idiv               U   U   U   U   U    all undefined
bt bts btr btc         M   U   U   U   U    CF = the tested bit
bsf bsr                U   U   M   U   U    ZF = 1 when the source is 0
tzcnt lzcnt            M   U   M   U   U    CF = the source was 0; ZF = the result is 0
popcnt                 0   0   M   0   0    ZF = the source was 0
comiss ucomiss         M   0   M   0   M    like an unsigned compare; PF = 1 means NaN
mov lea push pop       -   -   -   -   -    never change flags
movzx movsx cmovcc     -   -   -   -   -
setcc call ret jmp jcc -   -   -   -   -
```

`M` modified, `0`/`1` always cleared/set, `U` undefined (don't rely on it), `-` untouched. Each entry in the opcode reference has the exact per-form list in its **Flags** table, generated from the Zydis instruction tables.

## Surprises worth knowing

- **inc / dec don't touch CF.** A loop `dec ecx ; jnz` is fine, but `inc` can't be used to detect unsigned wrap.
- **xor eax, eax** clears CF and OF and sets ZF: compilers rely on that.
- **mov never sets flags.** `mov eax, [rcx] ; je` jumps on whatever the *previous* flag-setting instruction did. Look further up.
- **lea doesn't set flags** either, which is why compilers use it for arithmetic between a `cmp` and its `jcc`.
- A shift by **0** leaves every flag alone; a shift by a count in `cl` might be 0, so the flags after `shl eax, cl` are only defined when cl != 0.
- **Floating-point compares** use ZF/PF/CF, not SF/OF: read them with the unsigned jumps (see [[Condition codes]]).

## Changing flags in a hook

`ctx.rflags` holds them at the hooked instruction, and the thunk restores them last, so a change reaches the next instruction exactly. See [[ctx.rflags]].
