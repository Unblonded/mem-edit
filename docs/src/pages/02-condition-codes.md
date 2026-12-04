---
id: condition-codes
section: x86-64
summary: The sixteen conditions of jcc, setcc and cmovcc: what they test and when to use which.
---
# Condition codes

`jcc`, `setcc` and `cmovcc` all take one of sixteen conditions. The condition number (`cc`) is the low 4 bits of the opcode:

```text
jcc rel8      70+cc            jcc rel32   0F 80+cc
setcc r/m8    0F 90+cc         cmovcc      0F 40+cc
```

Flipping **bit 0** of `cc` inverts the condition: `74 je` <-> `75 jne`, `7C jl` <-> `7D jge`.

| cc | name | aliases | meaning | test | kind |
|----|------|---------|---------|------|------|
| 0 | o | | overflow | OF = 1 | flag |
| 1 | no | | no overflow | OF = 0 | flag |
| 2 | b | nae c | below (unsigned <) | CF = 1 | unsigned |
| 3 | ae | nb nc | above or equal (unsigned >=) | CF = 0 | unsigned |
| 4 | e | z | equal / zero | ZF = 1 | either |
| 5 | ne | nz | not equal / not zero | ZF = 0 | either |
| 6 | be | na | below or equal (unsigned <=) | CF = 1 or ZF = 1 | unsigned |
| 7 | a | nbe | above (unsigned >) | CF = 0 and ZF = 0 | unsigned |
| 8 | s | | sign (result negative) | SF = 1 | flag |
| 9 | ns | | not sign (result >= 0) | SF = 0 | flag |
| A | p | pe | parity even | PF = 1 | flag |
| B | np | po | parity odd | PF = 0 | flag |
| C | l | nge | less (signed <) | SF != OF | signed |
| D | ge | nl | greater or equal (signed >=) | SF = OF | signed |
| E | le | ng | less or equal (signed <=) | ZF = 1 or SF != OF | signed |
| F | g | nle | greater (signed >) | ZF = 0 and SF = OF | signed |

## Signed or unsigned

After `cmp a, b` the CPU sets every flag at once; the **jump** decides how to read them.

```text
             signed (int)        unsigned (size_t, pointers, uint)
a <  b       jl  (SF != OF)      jb  (CF = 1)
a <= b       jle                 jbe
a >  b       jg                  ja
a >= b       jge                 jae
a == b       je  (ZF = 1)        je
```

So the jump tells you the C type: a loop ending in `jl` counts with an `int`; a bounds check with `jae` compares unsigned sizes (and also catches negative indices, which look huge when unsigned).

## After test

`test a, b` computes `a & b`, sets ZF/SF/PF from it, and clears CF and OF:

```text
test eax, eax ; je    jump if eax == 0
test eax, eax ; jne   jump if eax != 0
test eax, eax ; js    jump if eax < 0  (signed)
test eax, eax ; jle   jump if eax <= 0 (signed: ZF=1 or SF!=OF, and OF is 0)
test al, 1    ; jne   jump if bit 0 is set
```

## After floating-point compares

`comiss` / `ucomiss` / `comisd` / `ucomisd` set **ZF, PF and CF** like an *unsigned* compare, and PF = 1 when either value is NaN:

```text
result          ZF PF CF
a > b           0  0  0          ja   jumps
a < b           0  0  1          jb   jumps
a == b          1  0  0          je   jumps
unordered (NaN) 1  1  1          jp   jumps
```

That's why compiled float code uses `ja`/`jb`/`jae`/`jbe` (never `jg`/`jl`) after a float compare, and why `==` on floats often compiles to `jp` + `jne` (NaN is not equal to anything).

## Changing the outcome in a hook

Hook the jump itself and set the flags it reads in `ctx.rflags` (CF 0x1, PF 0x4, ZF 0x40, SF 0x80, OF 0x800), or `ctx.Skip()` it to never jump. See [[ctx.rflags]] and [[Never / always jump]].
