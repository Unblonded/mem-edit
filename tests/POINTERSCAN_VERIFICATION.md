# Pointer scanner: what was wrong, what changed, how it was verified

Date: 2026-12-04. Branch `claude/pointer-scan-rework-5a0596`.

## What was wrong with the old scanner

Engine (`src/scan/pointerscan.cpp`):

1. **Missed paths: one global "visited" set.** The search was breadth-first, and an address was expanded only once,
   with the offsets of whichever path reached it first. Every other route through the same object was dropped. So
   were the longer paths through an address already met at a shallower level (an object reachable at depth 1 and
   depth 3). Whole families of real paths never appeared, and which ones appeared depended on thread timing.
2. **Silent truncation.** A 4M cap on the visited set stopped the search without telling anyone. The `maxResults`
   cut-off happened in whatever order the threads finished, not shortest-first.
3. **Progress bar stuck at 0** for the whole search phase (`m_total = 1, m_done = 0`).
4. **Race when a scan finished.** `Busy()` turned false before the results were committed. The app logged the old
   result count and left "Scanning..." in the status line for good.
5. **Dangling process pointer.** The worker held `&m_proc`. Detaching or attaching another process during a scan
   made it read through a closed (or reused) handle.
6. **Stale module list.** It used the UI's module snapshot from attach time, so static bases in DLLs loaded later
   were classed as heap. A rescan dropped every path in a module it didn't know yet.
7. **A slow verification pass that lost paths.** Each emitted path was resolved live on the spot, one at a time.
   Results also depended on what the game happened to be doing at that moment.
8. **Pointer chains into or through code.** Read-only code pages were scanned as pointer locations and accepted as
   pointer targets: return addresses, jump tables and code bytes that look like addresses. That wasted memory and
   produced junk.
9. **No cycle handling.** Linked lists gave endless `[[[S]+8]+0]+8...` repeats.
10. **32-bit arithmetic** didn't wrap at 4 GB when resolving.
11. **No thread-stack bases.**
12. **`Reset()` while a result was pending** let the stale result be committed on the next frame.
13. **Rescans ran on the UI thread**, so a large list froze x90.
14. **Out-of-memory** in a big scan crashed x90.

UI and glue (`src/app/app.cpp`):

15. Depth slider 1-7 in the panel but 1-16 in Settings. Bad max-offset and last-offset text silently became 0x800 / 0.
16. Selection and sort arrays re-synced only when the result *count* changed, so a new scan with the same count kept
    the old selection.
17. The Base column sorted by absolute address (0 after a load). "Resolves to" was never re-checked live.

## What changed

- **Engine rewritten as a level-set reverse search.**
  - *Snapshot:* every readable, pointer-aligned slot whose value lands in usable memory, read in parallel (4 MB
    chunks) and sorted by value. Code pages are skipped by default, and the game can be paused during the snapshot.
  - *Levels:* level k is the set of slots that reach the target in exactly k reads. It is built with one parallel
    sweep over the map against level k-1, so nothing depends on visiting order. A slot can sit on several levels.
    Path counts per node use prefix sums, which gives the total number of paths even when only `maxResults` are
    kept. A node cap (60M) stops deepening cleanly and says so.
  - *Collection:* walks down from static slots, shortest first, with no dead ends by construction. Paths that visit
    the same slot twice are skipped.
  - *Verification:* every kept path is resolved again against the live game, in parallel. Paths that changed since
    the snapshot are dropped and counted.
  - Static bases come from module images and, optionally, thread stacks. Paths do not continue through a static slot
    unless you turn that off.
  - Options: max depth (1-16), max offset, negative offsets, path ending, max results, thread stacks (count and
    bytes), stop at static, ignore code, mapped memory, pause the game.
  - *Path ending* (Cheat Engine's "pointers must end with specific offsets"): the offsets a path must end with, in
    path order with `?` for any level, e.g. `8, ?, 18`. Level k of the search adds the k-th offset from the end, so
    a given offset narrows that level's window to a single value. This is pruning, not a filter on the results:
    every slot that can't end the right way is never put on a level, and nothing is built above it. A path needs at
    least as many offsets as the ending has, so a static slot nearer the target than that is walked through rather
    than taken as a base. Rescans (by address or value) apply the ending too, and skip reading the paths without it.
    The ending is saved in the settings (`PtrEndsWith`, `PtrEndOffsets`) and in `.x90p` files (an `ends|` line),
    and comes back on load. "Find what writes" > *Pointer scan, last offset* fills it in.
- **The worker opens its own handle by PID**, so it always has a fresh module list and a detach can't pull the handle
  out from under it. Detach cancels the scan but keeps the paths for a rescan.
- **Rescans by address or by value run in the background**, in parallel, re-anchoring each module and thread stack to
  where it is now.
- **`THREADSTACKn` bases.** `Process::ThreadStackTops()` finds each thread's anchor, and `EvaluateAddress` understands
  `THREADSTACK0-1A8`, so these paths work in the address list and cheat tables. The anchor is the outermost return
  address into kernel32 below the TEB's StackBase, which is how Cheat Engine defines it. Windows starts each thread a
  random distance below StackBase, so anchoring at StackBase itself did not survive a restart; this was caught by the
  restart test.
- **Files.** Format v2 (`M|`, `T|`, `A|` lines). v1 files still load.
- **Panel.** Value type selector; scan summary with a statistics tooltip (map size, nodes per level, total paths);
  phase and percentage progress; Cancel. Live "Points to" (red when it moved) and "Value" columns. Sorting by base,
  path or address. Double-click adds a path to the list. "Scan for paths to where this leads". The input is
  validated. Advanced options live in Settings > Pointers & AOB, linked from a gear button as in the Scanner panel.
- **TestTarget.** A depth-6 chain with an interior pointer (needs a -20 offset), an offset larger than the default
  max offset (+1A40), a stack-local base, and per-run unique values. Also `--answers <file>` (where everything is)
  and `<file>.cmd` (key presses) so a test can drive it.

## Verification

### 1. Automated: `tests\build_pointerscan_test.ps1`

The test builds `pointerscan_test.exe` from x90's real `pointerscan.cpp` / `target.cpp` / `values.cpp`, plus TestTarget
as both 64-bit and 32-bit (WOW64). For each build it starts its own TestTarget and checks the following.

- **Known chains are found:**
  - hero HP `[[exe+g_world]+8]+18`
  - weapon ammo (depth 4) `[[[[exe+g_world]+8]+20]+8]+0`
  - deep value (depth 6, interior pointer) `[[[[[[exe+g_deep]+10]+18]+8]-20]+0]+2C`
  - big value `[[exe+g_big]+1A40]+4`
  - thread stack `[THREADSTACK0-xxx]+18`
- **Limits are honoured:** no negative offsets when they are off, no depth-6 path at depth 5, no +1A40 with max
  offset 1000.
- **Every path is true.** With the game frozen, every result resolves to the target both through the scanner's
  resolver and through `EvaluateAddress` on the expression x90 puts in the address list.
- **Exact match with a brute-force reference.** The reference is written independently: a plain recursive DFS over
  its own snapshot. Both run on the same frozen memory, and the result sets must be identical (nothing missed, nothing
  extra, no duplicates). That was checked for 7 configurations per build: depth 3/4/5, negative offsets, through
  statics, known last offset, and the depth-6 negative chain. The largest had 428,668 paths.
- **Known last offset:** a scan with last offset 18 returns exactly the paths of the full scan that end in +18.
- **Path endings:**
  - Parsing, formatting and matching: path order in; `?`, `*`, `0x` and signs are accepted; bad input is refused.
  - An ending longer than the max depth is refused.
  - On the deep chain, correct endings find it: `2C`, `0, 2C`, `-20, 0, 2C`, `8, ?, 0, 2C` and the full six.
  - Wrong endings exclude it: `-18, 0, 2C`, `8, 2C`. Every result of every scan ends as asked and resolves to the
    target.
  - Pruning: the search does far less work than a scan without the ending (checked in nodes searched, see the log).
  - Exactness:
    - With every static slot walked through, the ending scan equals the full scan filtered by the ending, for
      `8, 18`, `?, 18`, `?, ?, 18` and `8, ?`.
    - The brute-force reference agrees for 3 more configurations.
  - Rescans by address and by value with an ending keep exactly the paths that have it; a wrong ending drops the
    real chain.
  - The ending saves to and loads from `.x90p` files; a bad `ends|` line is refused.
  - After a restart, a rescan by value with `-20, 0, 2C` keeps the deep chain.
- **Results cap:** the kept paths are exactly the first ones of the uncapped scan.
- **Cancel, reset and destroy mid-scan:** clean, and the results are untouched.
- **Save and load:** a lossless round trip; v1 files load; a bad file is refused.
- **Rebuild inside the game** (TestTarget's `N` key moves the whole chain): a rescan by the new address keeps only
  paths that are still true, including `[[exe+g_world]+8]+18`. 3 of about 100,000 paths survive on 64-bit, 2 on
  32-bit.
- **Restart the game** (a new process, new heap):
  - Rescan by the new address: the module path and the `THREADSTACK0` path survive.
  - Rescan by value (a value that is different every run): the depth-6 chain survives. Every survivor ends on the
    new value.

  TestTarget allocates the same way every run, so heap-adjacent paths also survive a single restart. They are true
  in both runs, not false. More restarts or value changes weed them out, exactly as in any pointer scanner.

Final run, exit code 0 (paths trimmed to the repo root):

```
﻿
=== obj\tests\TestTarget64.exe ===
  pid 25612, 64-bit, TestTarget64.exe at 7FF760020000, hero hp 20D990802F8, deep value 20D99079DEC
  hero hp (depth 5, max offset 1000): 100000 paths in 116 ms, 68053 pointers in the map, 0 dropped live
      ["TestTarget64.exe"+2B360]+D78
      ["TestTarget64.exe"+2BB90]+9A4
      ["TestTarget64.exe"+30720]+A38
      ["TestTarget64.exe"+30F10]+D78
      [["TestTarget64.exe"+2B360]+340]+A18
      [["TestTarget64.exe"+2B360]+348]+9AE
  weapon ammo (depth 4 chain): 3000000 paths, expected one found
  deep value (depth 6, -20 hop): found with negative offsets, absent without them and at depth 5
  big value (+1A40): found with max offset 2000, absent with 1000
  thread stack: [THREADSTACK0-210]+18 found (100000 paths, 1 stacks)
  hero hp, depth 3                             scanner   2163 paths (   22 ms)  reference   2163 (     1 ms, 35768 visits)  identical
  hero hp, depth 4                             scanner  67156 paths (   89 ms)  reference  67156 (    36 ms, 1096940 visits)  identical
  hero hp, depth 3, negative offsets           scanner  12377 paths (   28 ms)  reference  12377 (     6 ms, 219046 visits)  identical
  hero hp, depth 3, through statics            scanner   5138 paths (   27 ms)  reference   5138 (     2 ms, 40732 visits)  identical
  hero hp, depth 5, last offset 18             scanner 408267 paths (  425 ms)  reference 408267 (   287 ms, 6987538 visits)  identical
  weapon ammo, depth 4                         scanner 387511 paths (  400 ms)  reference 387511 (   253 ms, 5668167 visits)  identical
  deep value, depth 6, +-100                   scanner  34931 paths (   56 ms)  reference  34931 (    19 ms, 336703 visits)  identical
  last offset 18: 12841 paths, identical to the 12841 of the full scan's 67156 that end in +18
  deep, ends with 2C                         34055 paths,      2878 nodes searched,    51 ms, deep chain found
  deep, ends with 0, 2C                        457 paths,      1366 nodes searched,    10 ms, deep chain found
  deep, ends with -20, 0, 2C                    72 paths,       413 nodes searched,     9 ms, deep chain found
  deep, ends with 8, ?, 0, 2C                   61 paths,       534 nodes searched,     9 ms, deep chain found
  deep, ends with 10, 18, 8, -20, 0, 2C          1 paths,        11 nodes searched,     9 ms, deep chain found
  deep, ends with -18, 0, 2C                     0 paths,         7 nodes searched,     6 ms, deep chain excluded
  deep, ends with 8, 2C                          0 paths,         1 nodes searched,     6 ms, deep chain excluded
  pruning, hero hp depth 5: no ending 4380 nodes (22 402 1227 1359 1370 ) 2308 ms, 2239615 paths; ending 8, 18: 3 nodes (2 1 ) 5 ms, 1 paths
  ending 8, 18     (through statics, depth 3):     14 paths = the full scan's 14 with that ending
  ending ?, 18     (through statics, depth 3):    379 paths = the full scan's 379 with that ending
  ending ?, ?, 18  (through statics, depth 3):    375 paths = the full scan's 375 with that ending
  ending 8, ?      (through statics, depth 3):     21 paths = the full scan's 21 with that ending
  hero hp, depth 4, ending 8, 18               scanner      1 paths (   15 ms)  reference      1 (     0 ms, 3 visits)  identical
  deep value, depth 6, ending -20, ?, 2C       scanner    972 paths (   14 ms)  reference    972 (     0 ms, 5944 visits)  identical
  hero hp, depth 3, ending ?, ?, 18            scanner    375 paths (   14 ms)  reference    375 (     0 ms, 6666 visits)  identical
  rescan with ending 8, 18: 1 of 67156 paths kept (exactly those with the ending)
  rescan with the wrong ending 10, 18: 0 paths left, the real chain dropped
  cap 3: kept 3 depth-1 paths; cancel/reset/destroy mid-scan: clean
  save/load: 90945 paths round-trip; v1 files load; bad files are refused
  rebuild inside the game (hero 20D990802F8 -> 20D99080298): 3 of 90945 paths still reach it
      survivor: [THREADSTACK0-478]+0
      survivor: [THREADSTACK0-210]+18
      survivor: [["TestTarget64.exe"+2BB68]+8]+18
  restarted: pid 17888, TestTarget64.exe at 7FF760020000, hero hp 1E15A8D0808 (was 20D990802F8)
  restart, rescan by address: 7089 of 90945 paths survive
      survivor: [THREADSTACK0-478]+0
      survivor: [THREADSTACK0-210]+18
      survivor: [[THREADSTACK0-3728]+368]+A8
      survivor: [[THREADSTACK0-35A8]+368]+A8
      survivor: [[THREADSTACK0-3538]+438]+A8
      survivor: [[THREADSTACK0-3518]+378]+A8
      survivor: [[THREADSTACK0-34B8]+438]+A8
      survivor: [[THREADSTACK0-34B0]+438]+A8
      survivor: [[THREADSTACK0-34A0]+438]+A8
      survivor: [[THREADSTACK0-3418]+668]+A8
      ... and 7079 more
  restart, rescan by value 1592608224: 31450 of 34055 deep paths survive
      survivor: [["KERNEL32.DLL"+C1BD0]+90]+2C
      survivor: [[["TestTarget64.exe"+2C3E0]+E8]+0]+2C
      survivor: [[["TestTarget64.exe"+306D8]-C8]-40]+2C
      survivor: [[["TestTarget64.exe"+306D8]-28]-40]+2C
      survivor: [[["TestTarget64.exe"+306F0]-C8]-40]+2C
      survivor: [[["TestTarget64.exe"+306F0]-28]-40]+2C
      survivor: [[["TestTarget64.exe"+30EE8]-10]-20]+2C
      survivor: [[["sechost.dll"+9E7B0]-20]-F0]+2C
      survivor: [[["sechost.dll"+9E7B8]-A0]-F0]+2C
      survivor: [[["sechost.dll"+9E7C0]-A0]-F0]+2C
      ... and 31440 more
  restart, rescan by value with ending -20, 0, 2C: 2 of 34055 deep paths survive
      survivor: [[[["TestTarget64.exe"+2BB68]+48]-20]+0]+2C
      survivor: [[[[[["TestTarget64.exe"+2BB78]+10]+18]+8]-20]+0]+2C

=== obj\tests\TestTarget32.exe ===
  pid 15648, 32-bit, TestTarget32.exe at 2C0000, hero hp 13D7690, deep value 13E167C
  hero hp (depth 5, max offset 1000): 100000 paths in 120 ms, 7397 pointers in the map, 0 dropped live
      [["TestTarget32.exe"+24998]+22C]+108
      [["TestTarget32.exe"+24998]+240]+A8
      [["TestTarget32.exe"+24998]+2EC]+78
      [["TestTarget32.exe"+24998]+2F8]+48
      [["TestTarget32.exe"+2499C]+8]+18
      [["TestTarget32.exe"+2499C]+C]+D8
  weapon ammo (depth 4 chain): 3000000 paths, expected one found
  deep value (depth 6, -20 hop): found with negative offsets, absent without them and at depth 5
  big value (+1A40): found with max offset 2000, absent with 1000
  thread stack: [THREADSTACK0-188]+18 found (100000 paths, 1 stacks)
  hero hp, depth 3                             scanner   1746 paths (   15 ms)  reference   1746 (     1 ms, 62596 visits)  identical
  hero hp, depth 4, last offset 18             scanner  10355 paths (   18 ms)  reference  10355 (    25 ms, 3479502 visits)  identical
  hero hp, depth 3, +-400                      scanner   5401 paths (   16 ms)  reference   5401 (     2 ms, 102602 visits)  identical
  hero hp, depth 3, through statics            scanner   2429 paths (   11 ms)  reference   2429 (     1 ms, 64473 visits)  identical
  hero hp, depth 4, last offset 18, max 400    scanner    478 paths (   17 ms)  reference    478 (     1 ms, 128397 visits)  identical
  weapon ammo, depth 4, last offset 0          scanner  10744 paths (   19 ms)  reference  10744 (    53 ms, 7967758 visits)  identical
  deep value, depth 6, +-80, last offset 2C    scanner  79331 paths (  114 ms)  reference  79331 (    44 ms, 898288 visits)  identical
  last offset 18: 249 paths, identical to the 249 of the full scan's 1746 that end in +18
  deep, ends with 2C                        974875 paths,      5174 nodes searched,  1145 ms, deep chain found
  deep, ends with 0, 2C                      23513 paths,      4342 nodes searched,    32 ms, deep chain found
  deep, ends with -20, 0, 2C                   214 paths,       914 nodes searched,     5 ms, deep chain found
  deep, ends with 8, ?, 0, 2C                  818 paths,      1286 nodes searched,     5 ms, deep chain found
  deep, ends with 10, 18, 8, -20, 0, 2C          1 paths,        10 nodes searched,     4 ms, deep chain found
  deep, ends with -18, 0, 2C                  1236 paths,      1903 nodes searched,     5 ms, deep chain excluded
  deep, ends with 8, 2C                          0 paths,         2 nodes searched,     3 ms, deep chain excluded
  pruning, hero hp depth 4: no ending 4180 nodes (9 417 1618 2136 ) 67 ms, 60752 paths; ending 8, 18: 3 nodes (2 1 ) 3 ms, 1 paths
  ending 8, 18     (through statics, depth 3):     22 paths = the full scan's 22 with that ending
  ending ?, 18     (through statics, depth 3):    508 paths = the full scan's 508 with that ending
  ending ?, ?, 18  (through statics, depth 3):    496 paths = the full scan's 496 with that ending
  ending 8, ?      (through statics, depth 3):     22 paths = the full scan's 22 with that ending
  hero hp, depth 4, ending 8, 18               scanner      1 paths (   15 ms)  reference      1 (     0 ms, 3 visits)  identical
  deep value, depth 6, ending -20, ?, 2C       scanner   2192 paths (   20 ms)  reference   2192 (     1 ms, 24867 visits)  identical
  hero hp, depth 3, ending ?, ?, 18            scanner    496 paths (   18 ms)  reference    496 (     0 ms, 32689 visits)  identical
  rescan with ending 8, 18: 1 of 1746 paths kept (exactly those with the ending)
  rescan with the wrong ending 10, 18: 0 paths left, the real chain dropped
  cap 3: kept 3 depth-2 paths; cancel/reset/destroy mid-scan: clean
  save/load: 100000 paths round-trip; v1 files load; bad files are refused
  rebuild inside the game (hero 13D7690 -> 13D7780): 2 of 100000 paths still reach it
      survivor: [THREADSTACK0-188]+18
      survivor: [["TestTarget32.exe"+2499C]+8]+18
  restarted: pid 5856, TestTarget32.exe at 2C0000, hero hp 15C7900 (was 13D7690)
  restart, rescan by address: 5984 of 100000 paths survive
      survivor: [THREADSTACK0-188]+18
      survivor: [["TestTarget32.exe"+24998]+22C]+108
      survivor: [["TestTarget32.exe"+2499C]+8]+18
      survivor: [["TestTarget32.exe"+26FF0]+9C]+108
      survivor: [["TestTarget32.exe"+26FFC]+9C]+108
      survivor: [[THREADSTACK0-1F64]+234]+108
      survivor: [[THREADSTACK0-1EC4]+234]+108
      survivor: [[THREADSTACK0-1E78]+954]+108
      survivor: [[THREADSTACK0-1DE0]+22C]+108
      survivor: [[THREADSTACK0-1058]+22C]+108
      ... and 5974 more
  restart, rescan by value 1592596192: 943735 of 974637 deep paths survive
      survivor: [["ntdll.dll"+13CAD0]-8C]+2C
      survivor: [["ntdll.dll"+13CAD4]-8C]+2C
      survivor: [["ntdll.dll"+13E864]-B8]+2C
      survivor: [[["TestTarget32.exe"+2424C]-FC]-50]+2C
      survivor: [[["TestTarget32.exe"+2424C]-F4]-58]+2C
      survivor: [[["TestTarget32.exe"+2424C]-F0]-60]+2C
      survivor: [[["TestTarget32.exe"+26FF0]+4]-28]+2C
      survivor: [[["TestTarget32.exe"+26FFC]+4]-28]+2C
      survivor: [[["TestTarget32.exe"+27458]-FC]-50]+2C
      survivor: [[["TestTarget32.exe"+27458]-F4]-58]+2C
      ... and 943725 more
  restart, rescan by value with ending -20, 0, 2C: 1 of 974637 deep paths survive
      survivor: [[[[[["TestTarget32.exe"+249A4]+10]+18]+8]-20]+0]+2C

6224867 checks, 0 failed
exit 0
```

### 2. GUI smoke test (scratch copy)

This ran on a scratch copy of `bin\Release\x90.exe` with its own `APPDATA`, attached to a scratch TestTarget64 and
driven by a Python SendInput script, on the 4K monitor at 175%.

- The pointer scan opens from Tools > Pointer Scan.
- A scan of hero HP gave "99,990 paths (the first of about 76,193,019), 5 levels, 69,367 pointers, 111 ms; 10 changed
  while scanning and were dropped". The live Points to and Value (100) columns filled in.
- After TestTarget rebuilt its world, *Keep still-valid* with the new address ran in the background and reported
  "2 of 99990 paths still reach 14BE16D71B8". The survivors were `[["TestTarget64.exe"+2BB68]+8]+18` (g_world) and
  `[["TestTarget64.exe"+2BB88]+0]+18` (g_stackHero, the static that points at main()'s local).
- Double-clicking a row added it to the Address List, where it resolved to the new address with value 100.
- The gear button opens Settings > Pointers & AOB with the new options.
- One layout bug was found and fixed: the "last offset is" checkbox label overlapped its input.
- Path endings (the same way, later): the "ends with" row lines up with the other inputs. Ticking it with `8, 18`
  and scanning hero HP gave "1 path ending ...8, 18, 2 levels, 68,045 pointers, 7 ms":
  `[["TestTarget64.exe"+2BB68]+8]+18` with value 100. A malformed ending (`8,,18`) is flagged next to the input
  and refused with "Bad path ending: an offset is missing between commas". ("1 paths" was fixed to "1 path".)

Not checked here: the panel on the 1080p / 100% monitor. Sizes use `Px()` like every other panel.

### Known limits (any pointer scanner has them)

- `THREADSTACKn` numbers threads in creation order. Threads that come and go between runs shift the numbers.
- Paths through objects the game always allocates the same way survive a single restart without being the "real"
  chain. Rescan more than once (another restart, or another value) to narrow down to the stable paths.
