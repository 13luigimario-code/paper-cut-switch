#!/usr/bin/env python3
"""The Switch build's profile (TTYD_SWITCH_PROFILE=1: /switch/papercut/profile.txt), named: per thread, where its
time goes, by function (self: the sampled pc's; total: anywhere in the pc and its recorded callers).

    profile_report.py <profile.txt> <symbols.txt[.gz]> [--top N]

The symbols are the build's map (the CI's ci-logs/switch-<region> branch, 5-symbols.txt.gz: llvm-nm -n -C), of the
same build the profile was taken with."""
import argparse
import bisect
import collections
import gzip


def load_symbols(path):
    opener = gzip.open if path.endswith(".gz") else open
    addresses, names = [], []
    with opener(path, "rt", errors="replace") as f:
        for line in f:
            parts = line.rstrip("\n").split(" ", 2)
            if len(parts) == 3:
                try:
                    addresses.append(int(parts[0], 16))
                except ValueError:
                    continue
                names.append(parts[2])
    return addresses, names


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("profile")
    ap.add_argument("symbols")
    ap.add_argument("--top", type=int, default=25)
    args = ap.parse_args()
    addresses, names = load_symbols(args.symbols)

    def name(offset):
        if offset == 0:
            return None
        i = bisect.bisect_right(addresses, offset) - 1
        return names[i] if i >= 0 else "?"

    starts, rows = {}, []
    with open(args.profile) as f:
        for line in f:
            if line.startswith("#"):
                print(line.strip())
            elif line.startswith("@"):
                t, start = line[1:].split()
                starts[int(t)] = int(start, 16)
            elif line.strip():
                p = line.split()
                rows.append((int(p[0]), int(p[1]), [int(x, 16) for x in p[2:]]))

    per_thread = collections.Counter()
    for t, count, _ in rows:
        per_thread[t] += count
    for t, total in per_thread.most_common():
        label = "main" if starts.get(t, 0) == 0 else "started at %s" % name(starts[t])
        print("\n== thread %d (%s): %d samples" % (t, label, total))
        own, anywhere = collections.Counter(), collections.Counter()
        for tt, count, chain in rows:
            if tt != t:
                continue
            own[name(chain[0])] += count
            for n in set(filter(None, map(name, chain))):
                anywhere[n] += count
        print("  self:")
        for n, c in own.most_common(args.top):
            print("    %5.1f%%  %s" % (100.0 * c / total, n[:140]))
        print("  total (with its callers):")
        for n, c in anywhere.most_common(args.top):
            print("    %5.1f%%  %s" % (100.0 * c / total, n[:140]))


if __name__ == "__main__":
    main()
