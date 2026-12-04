# Condition codes

The 16 conditions shared by `jcc`, `setcc` and `cmovcc`. The condition number (`cc`) is the low 4 bits
of the opcode: `jcc rel8` is `70+cc`, `jcc rel32` is `0F 80+cc`, `setcc` is `0F 90+cc`, `cmovcc` is
`0F 40+cc`. Flipping bit 0 of `cc` inverts the condition (`74 je` <-> `75 jne`).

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
