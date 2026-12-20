# Analysis scripts

Scripts that read NieR:Automata's executables from disk: for finding what to fix, making FAR
patterns that hold in every build, and checking a fix in the game.  Addresses are RVAs in hex, as
FAR's comments write them (exe+266010 -> `266010`; `exe+266010` and `0x266010` work too).

## Setup

Python 3 with capstone and numpy:

```
pip install capstone numpy
```

The scripts that check every build look for a folder with one folder per release, the
executables inside (`2026_Steam_hotfix\NieRAutomata.exe`, `...\NieRAutomataCompat.exe`).  Give it with
`--builds <folder>` or set `NIER_EXECUTABLES`.  Folders whose names start with a year before 2021 are
left out.  A packed exe can't be read; a copy named `<exe>.unpacked.exe` next to it is used instead.

## The scripts

| Script | What it tells |
|---|---|
| `disasm.py <exe> <from> [<to>]` | The instructions in a range, or the whole function piece around one address; float constants shown |
| `function_of.py <exe> <rva>... [--owners]` | The function an address is in, all its pieces, and with `--owners` the classes whose vtables reach it |
| `callers.py <exe> <rva>...` | Every call and jmp to an address, and the function each is in |
| `vtable_slots.py <exe> <rva>...` | Which class's vtable holds a function, and in which slot |
| `field_users.py <exe> <offset>... [--in <rva>]` | Every instruction that reads or writes `[reg+offset]`: what uses a field of an object |
| `const_users.py <exe> <float>... [--in <rva>]` | Every instruction that loads a float constant such as 0.05 |
| `find_pattern.py "<pattern>"... [--exe <path>]` | How often a FAR pattern matches in every build, and where |
| `far_sites_in.py <exe> <rva>...` | The `exe+` addresses in FAR's source that lie in a function: whether FAR already changes it |
| `ease_scan.py <exe> <out.tsv>` | Every ease that moves a point a fixed share of the way each time it runs (per frame), from the game's vector helpers |
| `ease_patterns.py <sites> <out.tsv>` | FAR patterns for those eases, counted in every build |
| `jumps_into.py <exe> <patterns.tsv>...` | Whether any branch lands inside the bytes a fix replaces |
| `ease_fit.py <watch.csv> <column>` | How fast a value goes back after being pushed, from a Special K `sk_watch` recording |

`nierexe.py` holds what they share: sections, functions from .pdata, calls, vtables, patterns and
the list of builds.  Each script explains itself when run without arguments (or with `-h`).

## Fixing eases that run per frame

What was done for the eases in fps_fixes.cpp's "Points moved a fixed share of the way each frame":

1. `ease_scan.py` on the Steam hotfix exe (a few minutes).  `<out>.tsv` lists the eases with a
   constant share; `<out>_computed.tsv` the others, with every value that can reach the share.  A
   choice of constants (0.02 or 1) is fixed the same way; one read from a field or worked out each
   frame needs a closer look, since some already count time.
2. Leave out what FAR already fixes: `far_sites_in.py` on each function, and look at the fix
   groups FAR has for that object.
3. `ease_patterns.py` on the calls to fix.  Every build should say 1.  Where the Compat exe says 0,
   run it again with `--base 2026_Steam_hotfix/Compat` and give that pattern to the entry as its
   other one.
4. `jumps_into.py` on the patterns, then add `rate_share` entries: the `len` column is the entry's
   length, the `offset` column its offset.
5. In the game: record the value with `sk_watch` while pushing it away once with `sk_write`, at 60
   and at a higher frame rate, and compare the rates `ease_fit.py` gives.  Fixed, they match; a
   per-frame ease doubles at 120 FPS.  The deploy log line "Frame-rate fixes: N of N installed"
   says whether every group found its patterns: a group installs only if all of its entries do.
