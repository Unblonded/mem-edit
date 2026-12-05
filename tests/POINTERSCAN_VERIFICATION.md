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
- **Pointer maps** (Cheat Engine's pointermaps). *Save map* takes the same snapshot a scan takes (every pointer
  slot and its value), plus every module's name and base, every thread's stack top, and the value's address in this
  run, and writes it to a `.x90pm` file (binary, slots sorted by address). Saving one in each run of the game and
  adding them to the panel makes a scan keep only the paths that also lead to each map's target inside that map. The
  check runs while the paths are collected, one link at a time: a branch whose link isn't a pointer in some map is
  never followed, and the results limit only counts paths that pass. *Keep the paths that work in them* runs the same
  check on the current list (a scan, or paths loaded from a file) with no game needed. A map from the wrong bitness
  is refused.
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
- **Pointer maps:**
  - In the first run, maps are saved for hero HP and the deep value. The header round-trips (target, pointer size,
    process, count); the hero chain leads to the hero inside the map; a cut-short file and a path file are refused.
  - After the restart, for hero HP (module + thread stack bases) and the depth-6 chain: the scan with the map returns
    exactly the paths of a plain scan that lead to the map's target inside the map, the real chain among them, and
    fewer than the plain scan. *Keep the paths that work in them* on the plain results gives the same set.
  - The wrong map (the deep value's, while scanning hero HP) keeps nothing; the same map twice equals it once; a
    missing map file fails the scan with a message.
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
'vswhere.exe' is not recognized as an internal or external command,
operable program or batch file.
pointerscan_test.cpp
pointerscan.cpp
target.cpp
values.cpp
Generating Code...
'vswhere.exe' is not recognized as an internal or external command,
operable program or batch file.
main.cpp
'vswhere.exe' is not recognized as an internal or external command,
operable program or batch file.
main.cpp

=== obj\tests\TestTarget64.exe ===
  pid 27480, 64-bit, TestTarget64.exe at 7FF647A50000, hero hp 25D76701598, deep value 25D766FA9CC
  hero hp (depth 5, max offset 1000): 100000 paths in 111 ms, 68062 pointers in the map, 0 dropped live
      ["TestTarget64.exe"+2BB68]+D88
      ["TestTarget64.exe"+2BB78]+DC8
      ["TestTarget64.exe"+2BB98]+C88
      [["TestTarget64.exe"+2B360]+CA8]+EC8
      [["TestTarget64.exe"+2B360]+DF8]+18
      [["TestTarget64.exe"+2B360]+E98]+B48
  weapon ammo (depth 4 chain): 3000000 paths, expected one found
  deep value (depth 6, -20 hop): found with negative offsets, absent without them and at depth 5
  big value (+1A40): found with max offset 2000, absent with 1000
  thread stack: [THREADSTACK0-210]+18 found (100000 paths, 1 stacks)
  hero hp, depth 3                             scanner   8199 paths (   16 ms)  reference   8199 (     3 ms, 106390 visits)  identical
  hero hp, depth 4                             scanner 252439 paths (  253 ms)  reference 252439 (   144 ms, 3833013 visits)  identical
  hero hp, depth 3, negative offsets           scanner  47466 paths (   75 ms)  reference  47466 (    20 ms, 649890 visits)  identical
  hero hp, depth 3, through statics            scanner  11568 paths (   32 ms)  reference  11568 (     4 ms, 117352 visits)  identical
  hero hp, depth 5, last offset 18             scanner 197842 paths (  219 ms)  reference 197842 (   121 ms, 4137853 visits)  identical
  weapon ammo, depth 4                         scanner 268929 paths (  264 ms)  reference 268929 (   158 ms, 4140699 visits)  identical
  deep value, depth 6, +-100                   scanner  32962 paths (   57 ms)  reference  32962 (    17 ms, 327851 visits)  identical
  last offset 18: 6675 paths, identical to the 6675 of the full scan's 252439 that end in +18
  deep, ends with 2C                         32959 paths,      2938 nodes searched,    49 ms, deep chain found
  deep, ends with 0, 2C                        121 paths,       600 nodes searched,     9 ms, deep chain found
  deep, ends with -20, 0, 2C                    46 paths,       138 nodes searched,     9 ms, deep chain found
  deep, ends with 8, ?, 0, 2C                    2 paths,        90 nodes searched,     8 ms, deep chain found
  deep, ends with 10, 18, 8, -20, 0, 2C          1 paths,        12 nodes searched,     9 ms, deep chain found
  deep, ends with -18, 0, 2C                     0 paths,         8 nodes searched,     6 ms, deep chain excluded
  deep, ends with 8, 2C                          0 paths,         1 nodes searched,     5 ms, deep chain excluded
  pruning, hero hp depth 5: no ending 4401 nodes (43 345 1261 1376 1376 ) 4909 ms, 5000000 paths; ending 8, 18: 3 nodes (2 1 ) 5 ms, 1 paths
  ending 8, 18     (through statics, depth 3):     14 paths = the full scan's 14 with that ending
  ending ?, 18     (through statics, depth 3):    291 paths = the full scan's 291 with that ending
  ending ?, ?, 18  (through statics, depth 3):    284 paths = the full scan's 284 with that ending
  ending 8, ?      (through statics, depth 3):     25 paths = the full scan's 25 with that ending
  hero hp, depth 4, ending 8, 18               scanner      1 paths (   15 ms)  reference      1 (     0 ms, 3 visits)  identical
  deep value, depth 6, ending -20, ?, 2C       scanner    934 paths (   15 ms)  reference    934 (     0 ms, 5111 visits)  identical
  hero hp, depth 3, ending ?, ?, 18            scanner    284 paths (   13 ms)  reference    284 (     0 ms, 5221 visits)  identical
  rescan with ending 8, 18: 1 of 252439 paths kept (exactly those with the ending)
  rescan with the wrong ending 10, 18: 0 paths left, the real chain dropped
  cap 3: kept 3 depth-1 paths; cancel/reset/destroy mid-scan: clean
  save/load: 100000 paths round-trip; v1 files load; bad files are refused
  Pointer map saved: 68062 pointers (1.0 MB), value at 25D766FA9CC
  pointer maps: 68062 pointers, header and paths check out; broken files refused
  rebuild inside the game (hero 25D76701598 -> 25D76701A78): 3 of 100000 paths still reach it
      survivor: [THREADSTACK0-478]+0
      survivor: [THREADSTACK0-210]+18
      survivor: [["TestTarget64.exe"+2BB68]+8]+18
  restarted: pid 16676, TestTarget64.exe at 7FF647A50000, hero hp 1EE500F1448 (was 25D76701598)
  restart, rescan by address: 3 of 100000 paths survive
      survivor: [THREADSTACK0-478]+0
      survivor: [THREADSTACK0-210]+18
      survivor: [["TestTarget64.exe"+2BB68]+8]+18
  restart, rescan by value 1592607012: 32412 of 32840 deep paths survive
      survivor: [["KERNEL32.DLL"+C1BD0]+90]+2C
      survivor: [[["TestTarget64.exe"+2BB60]+E8]-40]+2C
      survivor: [[["TestTarget64.exe"+306D8]-50]+0]+2C
      survivor: [[["TestTarget64.exe"+306D8]-30]+0]+2C
      survivor: [[["TestTarget64.exe"+306F0]-50]+0]+2C
      survivor: [[["TestTarget64.exe"+306F0]-30]+0]+2C
      survivor: [[["TestTarget64.exe"+30EE8]-10]-20]+2C
      survivor: [[["sechost.dll"+9E7B0]-20]-F0]+2C
      survivor: [[["sechost.dll"+9E7B8]-A0]-F0]+2C
      survivor: [[["sechost.dll"+9E7C0]-A0]-F0]+2C
      ... and 32402 more
  restart, rescan by value with ending -20, 0, 2C: 3 of 32840 deep paths survive
      survivor: [[[[[["TestTarget64.exe"+2BB68]+8]+20]-F8]-20]+0]+2C
      survivor: [[[[[["TestTarget64.exe"+2BB78]+10]+18]+8]-20]+0]+2C
      survivor: [[[[[["TestTarget64.exe"+2BB88]+0]+20]-F8]-20]+0]+2C
  maps hero: 657941 paths without the map, 3 with it (582 ms vs 40 ms)
      survivor: [THREADSTACK0-478]+0
      survivor: [THREADSTACK0-210]+18
      survivor: [["TestTarget64.exe"+2BB68]+8]+18
  maps deep: 62 paths without the map, 7 with it (9 ms vs 10 ms)
      survivor: [[["TestTarget64.exe"+306D8]-50]+0]+2C
      survivor: [[["TestTarget64.exe"+306D8]-30]+0]+2C
      survivor: [[["TestTarget64.exe"+306F0]-50]+0]+2C
      survivor: [[["TestTarget64.exe"+306F0]-30]+0]+2C
      survivor: [[[[[["TestTarget64.exe"+2BB68]+8]+20]-F8]-20]+0]+2C
      ... and 2 more
  maps: the wrong map keeps nothing, two maps = both, a missing map fails with 'Pointer map 1: can't open the file'

=== obj\tests\TestTarget32.exe ===
  pid 26592, 32-bit, TestTarget32.exe at 2B0000, hero hp B239E0, deep value B30A44
  hero hp (depth 5, max offset 1000): 100000 paths in 136 ms, 17506 pointers in the map, 0 dropped live
      ["TestTarget32.exe"+2424C]+758
      ["TestTarget32.exe"+249B0]+424
      ["TestTarget32.exe"+27014]+4A8
      ["TestTarget32.exe"+27458]+758
      ["sechost.dll"+78E30]+3A8
      [["TestTarget32.exe"+2424C]+2B0]+498
  weapon ammo (depth 4 chain): 3000000 paths, expected one found
  deep value (depth 6, -20 hop): found with negative offsets, absent without them and at depth 5
  big value (+1A40): found with max offset 2000, absent with 1000
  thread stack: [THREADSTACK0-188]+18 found (100000 paths, 1 stacks)
  hero hp, depth 3                             scanner  12060 paths (   20 ms)  reference  12060 (     5 ms, 275397 visits)  identical
  hero hp, depth 4, last offset 18             scanner  33313 paths (   49 ms)  reference  33313 (    30 ms, 3172895 visits)  identical
  hero hp, depth 3, +-400                      scanner  16832 paths (   30 ms)  reference  16832 (     5 ms, 85274 visits)  identical
  hero hp, depth 3, through statics            scanner  18741 paths (   30 ms)  reference  18741 (     9 ms, 307399 visits)  identical
  hero hp, depth 4, last offset 18, max 400    scanner    728 paths (   21 ms)  reference    728 (     1 ms, 121820 visits)  identical
  weapon ammo, depth 4, last offset 0          scanner  30221 paths (   51 ms)  reference  30221 (    51 ms, 7306293 visits)  identical
  deep value, depth 6, +-80, last offset 2C    scanner   4479 paths (   14 ms)  reference   4479 (     2 ms, 40172 visits)  identical
  last offset 18: 341 paths, identical to the 341 of the full scan's 12060 that end in +18
  deep, ends with 2C                       2688815 paths,     28033 nodes searched,  2864 ms, deep chain found
  deep, ends with 0, 2C                      65238 paths,     17967 nodes searched,    76 ms, deep chain found
  deep, ends with -20, 0, 2C                  6728 paths,      8111 nodes searched,    13 ms, deep chain found
  deep, ends with 8, ?, 0, 2C                  173 paths,       760 nodes searched,     6 ms, deep chain found
  deep, ends with 10, 18, 8, -20, 0, 2C          1 paths,         8 nodes searched,     4 ms, deep chain found
  deep, ends with -18, 0, 2C                     0 paths,         4 nodes searched,     4 ms, deep chain excluded
  deep, ends with 8, 2C                          0 paths,         1 nodes searched,     3 ms, deep chain excluded
  pruning, hero hp depth 4: no ending 12058 nodes (53 615 1923 9467 ) 875 ms, 866698 paths; ending 8, 18: 3 nodes (2 1 ) 3 ms, 1 paths
  ending 8, 18     (through statics, depth 3):     22 paths = the full scan's 22 with that ending
  ending ?, 18     (through statics, depth 3):    574 paths = the full scan's 574 with that ending
  ending ?, ?, 18  (through statics, depth 3):    564 paths = the full scan's 564 with that ending
  ending 8, ?      (through statics, depth 3):     36 paths = the full scan's 36 with that ending
  hero hp, depth 4, ending 8, 18               scanner      1 paths (   14 ms)  reference      1 (     0 ms, 3 visits)  identical
  deep value, depth 6, ending -20, ?, 2C       scanner    118 paths (   19 ms)  reference    118 (     0 ms, 741 visits)  identical
  hero hp, depth 3, ending ?, ?, 18            scanner    564 paths (   19 ms)  reference    564 (     0 ms, 31174 visits)  identical
  rescan with ending 8, 18: 1 of 12060 paths kept (exactly those with the ending)
  rescan with the wrong ending 10, 18: 0 paths left, the real chain dropped
  cap 3: kept 3 depth-1 paths; cancel/reset/destroy mid-scan: clean
  save/load: 100000 paths round-trip; v1 files load; bad files are refused
  Pointer map saved: 17506 pointers (0.3 MB), value at B30A44
  pointer maps: 17506 pointers, header and paths check out; broken files refused
  rebuild inside the game (hero B239E0 -> B23740): 2 of 100000 paths still reach it
      survivor: [THREADSTACK0-188]+18
      survivor: [["TestTarget32.exe"+2499C]+8]+18
  restarted: pid 11656, TestTarget32.exe at 2B0000, hero hp 1193800 (was B239E0)
  restart, rescan by address: 2 of 100000 paths survive
      survivor: [THREADSTACK0-188]+18
      survivor: [["TestTarget32.exe"+2499C]+8]+18
  restart, rescan by value 1592601992: 1 of 2688814 deep paths survive
      survivor: [[[[[["TestTarget32.exe"+249A4]+10]+18]+8]-20]+0]+2C
  restart, rescan by value with ending -20, 0, 2C: 1 of 2688814 deep paths survive
      survivor: [[[[[["TestTarget32.exe"+249A4]+10]+18]+8]-20]+0]+2C
  maps hero: 1726697 paths without the map, 2 with it (1577 ms vs 41 ms)
      survivor: [THREADSTACK0-188]+18
      survivor: [["TestTarget32.exe"+2499C]+8]+18
  maps deep: 197 paths without the map, 1 with it (4 ms vs 4 ms)
      survivor: [[[[[["TestTarget32.exe"+249A4]+10]+18]+8]-20]+0]+2C
  maps: the wrong map keeps nothing, two maps = both, a missing map fails with 'Pointer map 1: can't open the file'

14991150 checks, 0 failed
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

- Sorting by Value (later): on 99,910 hero HP paths, after TestTarget rebuilt its world so paths led to different
  values, the first click on Value put the highest (7,798,895) on top and the second put the 0s first, in about a
  second.

- Pointer maps (later): with hero HP's address in Target, *Save map* wrote a 1 MB `.x90pm` file and reported
  "Pointer map saved: 68,014 pointers (1.0 MB), value at ...". After restarting TestTarget (x90 reattached on its own),
  a plain scan of the new address gave 99,959 paths, the first of about 8.9 million. *Add map* listed the file with
  its process, address and pointer count; the same scan with "use in scans" gave 99,903 paths, the first ones that
  pass the map out of about 9.8 million before the check ("...that also work in the pointer map"), with `[["TestTarget64.exe"+2BB68]+8]+18`
  among them. TestTarget lays out its heap the same way every run, so a single map cuts less here than the automated
  test's frozen, depth-4 case. The long summary ran off the narrow window, so the status line now wraps.

Not checked here: the panel on the 1080p / 100% monitor. Sizes use `Px()` like every other panel.

### Known limits (any pointer scanner has them)

- `THREADSTACKn` numbers threads in creation order. Threads that come and go between runs shift the numbers.
- Paths through objects the game always allocates the same way survive a single restart without being the "real"
  chain. Rescan more than once (another restart, or another value) to narrow down to the stable paths.
