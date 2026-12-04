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
  - Options: max depth (1-16), max offset, negative offsets, known last offset, max results, thread stacks (count and
    bytes), stop at static, ignore code, mapped memory, pause the game.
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
=== obj\tests\TestTarget64.exe ===
  pid 23292, 64-bit, TestTarget64.exe at 7FF7EAB80000, hero hp 21FA4BF0828, deep value 21FA4BEA02C
  hero hp (depth 5, max offset 1000): 100000 paths in 109 ms, 68050 pointers in the map, 0 dropped live
      ["TestTarget64.exe"+2BB90]+ED4
      ["TestTarget64.exe"+30720]+F68
      [["TestTarget64.exe"+2B360]+340]+F48
      [["TestTarget64.exe"+2B360]+348]+EDE
      [["TestTarget64.exe"+2B360]+350]+ED4
      [["TestTarget64.exe"+2B360]+AE8]+7B8
  weapon ammo (depth 4 chain): 3000000 paths, expected one found
  deep value (depth 6, -20 hop): found with negative offsets, absent without them and at depth 5
  big value (+1A40): found with max offset 2000, absent with 1000
  thread stack: [THREADSTACK0-210]+18 found (100000 paths, 1 stacks)
  hero hp, depth 3                             scanner   4089 paths (   14 ms)  reference   4089 (     2 ms, 57687 visits)  identical
  hero hp, depth 4                             scanner 142383 paths (  163 ms)  reference 142383 (    73 ms, 2027289 visits)  identical
  hero hp, depth 3, negative offsets           scanner  11310 paths (   28 ms)  reference  11310 (     5 ms, 209897 visits)  identical
  hero hp, depth 3, through statics            scanner   5384 paths (   14 ms)  reference   5384 (     2 ms, 61334 visits)  identical
  hero hp, depth 5, last offset 18             scanner 401082 paths (  441 ms)  reference 401082 (   271 ms, 7031024 visits)  identical
  weapon ammo, depth 4                         scanner 428668 paths (  450 ms)  reference 428668 (   271 ms, 6157049 visits)  identical
  deep value, depth 6, +-100                   scanner  44233 paths (   73 ms)  reference  44233 (    23 ms, 389160 visits)  identical
  last offset 18: 12856 paths, identical to the 12856 of the full scan's 142383 that end in +18
  cap 3: kept 3 depth-1 paths; cancel/reset/destroy mid-scan: clean
  save/load: 99942 paths round-trip; v1 files load; bad files are refused
  rebuild inside the game (hero 21FA4BF0828 -> 21FA4BF0708): 3 of 99942 paths still reach it
      survivor: [THREADSTACK0-478]+0
      survivor: [THREADSTACK0-210]+18
      survivor: [["TestTarget64.exe"+2BB68]+8]+18
  restarted: pid 28032, TestTarget64.exe at 7FF7EAB80000, hero hp 1BD6B3201F8 (was 21FA4BF0828)
  restart, rescan by address: 548 of 99942 paths survive
      survivor: [THREADSTACK0-478]+0
      survivor: [THREADSTACK0-210]+18
      survivor: [["TestTarget64.exe"+2BB68]+8]+18
      survivor: [[[THREADSTACK0-3728]+1A0]+F48]+18
      survivor: [[[THREADSTACK0-3728]+2F8]+108]+18
      survivor: [[[THREADSTACK0-3728]+398]+48]+18
      survivor: [[[THREADSTACK0-35A8]+1A0]+F48]+18
      survivor: [[[THREADSTACK0-35A8]+2F8]+108]+18
      survivor: [[[THREADSTACK0-35A8]+398]+48]+18
      survivor: [[[THREADSTACK0-3538]+270]+F48]+18
      ... and 538 more
  restart, rescan by value 1592618368: 33066 of 34786 deep paths survive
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
      ... and 33056 more

=== obj\tests\TestTarget32.exe ===
  pid 17216, 32-bit, TestTarget32.exe at 100000, hero hp ED76F0, deep value EE183C
  hero hp (depth 5, max offset 1000): 100000 paths in 116 ms, 5353 pointers in the map, 0 dropped live
      [["TestTarget32.exe"+24998]+22C]+138
      [["TestTarget32.exe"+24998]+240]+78
      [["TestTarget32.exe"+24998]+288]+A8
      [["TestTarget32.exe"+24998]+2D0]+D8
      [["TestTarget32.exe"+24998]+2E0]+168
      [["TestTarget32.exe"+24998]+2EC]+108
  weapon ammo (depth 4 chain): 3000000 paths, expected one found
  deep value (depth 6, -20 hop): found with negative offsets, absent without them and at depth 5
  big value (+1A40): found with max offset 2000, absent with 1000
  thread stack: [THREADSTACK0-188]+18 found (100000 paths, 1 stacks)
  hero hp, depth 3                             scanner   2300 paths (   17 ms)  reference   2300 (     1 ms, 76176 visits)  identical
  hero hp, depth 4, last offset 18             scanner  10657 paths (   16 ms)  reference  10657 (    28 ms, 3498754 visits)  identical
  hero hp, depth 3, +-400                      scanner   5519 paths (   12 ms)  reference   5519 (     2 ms, 132667 visits)  identical
  hero hp, depth 3, through statics            scanner   2849 paths (   12 ms)  reference   2849 (     1 ms, 77449 visits)  identical
  hero hp, depth 4, last offset 18, max 400    scanner    323 paths (   15 ms)  reference    323 (     1 ms, 122152 visits)  identical
  weapon ammo, depth 4, last offset 0          scanner  13149 paths (   18 ms)  reference  13149 (    48 ms, 7904315 visits)  identical
  deep value, depth 6, +-80, last offset 2C    scanner  77732 paths (   99 ms)  reference  77732 (    39 ms, 838435 visits)  identical
  last offset 18: 262 paths, identical to the 262 of the full scan's 2300 that end in +18
  cap 3: kept 3 depth-2 paths; cancel/reset/destroy mid-scan: clean
  save/load: 99958 paths round-trip; v1 files load; bad files are refused
  rebuild inside the game (hero ED76F0 -> ED77B0): 2 of 99958 paths still reach it
      survivor: [THREADSTACK0-188]+18
      survivor: [["TestTarget32.exe"+2499C]+8]+18
  restarted: pid 25352, TestTarget32.exe at 100000, hero hp 1117660 (was ED76F0)
  restart, rescan by address: 2 of 99958 paths survive
      survivor: [THREADSTACK0-188]+18
      survivor: [["TestTarget32.exe"+2499C]+8]+18
  restart, rescan by value 1592615688: 890850 of 964916 deep paths survive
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
      ... and 890840 more

6292185 checks, 0 failed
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

Not checked here: the panel on the 1080p / 100% monitor. Sizes use `Px()` like every other panel.

### Known limits (any pointer scanner has them)

- `THREADSTACKn` numbers threads in creation order. Threads that come and go between runs shift the numbers.
- Paths through objects the game always allocates the same way survive a single restart without being the "real"
  chain. Rescan more than once (another restart, or another value) to narrow down to the stable paths.
