# Copyright 2026  Aemony. Licensed under the MIT License (see LICENSE).

"""find_pattern.py "<pattern>"... [--exe <path>] [--builds <folder>]

Where a FAR pattern ("F3 0F 10 15 ?? ?? ?? ??") matches in .text: in every 2021+ build (default),
or in one exe.  Prints how many times, and the first few RVAs.  FAR's FindAll does not count
overlapping matches, and neither does this.
"""
import argparse

from nierexe import Exe, builds, find_pattern


def main ():
    ap = argparse.ArgumentParser (description = __doc__, formatter_class = argparse.RawDescriptionHelpFormatter)
    ap.add_argument ('patterns', nargs = '+')
    ap.add_argument ('--exe')
    ap.add_argument ('--builds', help = 'the folder of builds (default: NIER_EXECUTABLES)')
    a = ap.parse_args ()
    targets = [(a.exe, a.exe)] if a.exe else builds (a.builds)
    exes = [(name, Exe (path)) for name, path in targets]
    for p in a.patterns:
        print (p)
        for name, exe in exes:
            hits = find_pattern (exe, p)
            print ('  %-28s %d  %s' % (name, len (hits), ' '.join ('%X' % h for h in hits [:6]) + (' ...' if len (hits) > 6 else '')))


if __name__ == '__main__':
    main ()
