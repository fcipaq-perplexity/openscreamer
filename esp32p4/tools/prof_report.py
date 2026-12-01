#!/usr/bin/env python3
"""
Summarise the pc_sampler profiler output (CONFIG_OS_PROFILER).

Reads a serial monitor log containing "PROF <pc> <count>" lines, maps the
addresses to functions/lines with addr2line on the ELF of the *same* build,
and prints functions ranked by samples (all reports in the log summed).

    python tools/prof_report.py monitor.log build/openscreamer_esp32p4.elf [--lines 3] [--top 30]

Needs riscv32-esp-elf-addr2line on PATH (". $IDF_PATH/export.sh").
"""
import argparse
import collections
import re
import subprocess
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("log")
    ap.add_argument("elf")
    ap.add_argument("--top", type=int, default=30, help="functions to show")
    ap.add_argument("--lines", type=int, default=3, help="hottest source lines per function")
    ap.add_argument("--addr2line", default="riscv32-esp-elf-addr2line")
    args = ap.parse_args()

    pcs = collections.Counter()
    mc_calls = collections.Counter()
    mc_kib = collections.Counter()
    reports = 0
    for line in open(args.log, errors="replace"):
        m = re.search(r"\bPROF ([0-9a-fA-F]{8}) (\d+)", line)
        if m:
            pcs[int(m.group(1), 16)] += int(m.group(2))
            continue
        m = re.search(r"\bMEMCPY ([0-9a-fA-F]{8}) (\d+) (\d+)", line)
        if m:
            ra = int(m.group(1), 16)
            mc_calls[ra] += int(m.group(2))
            mc_kib[ra] += int(m.group(3))
        elif re.search(r"prof: core \d+: \d+ samples", line):
            reports += 1
    if not pcs:
        sys.exit("no PROF lines found")

    addrs = sorted(pcs)
    out = subprocess.run([args.addr2line, "-f", "-C", "-e", args.elf] + ["0x%x" % a for a in addrs],
                         capture_output=True, text=True, check=True).stdout.splitlines()
    funcs = collections.Counter()
    lines = collections.defaultdict(collections.Counter)
    for i, a in enumerate(addrs):
        fn = out[2 * i] if 2 * i < len(out) else "??"
        loc = out[2 * i + 1] if 2 * i + 1 < len(out) else "??:0"
        loc = re.sub(r".*/(external/lba2-classic-community/|components/|esp-idf[^/]*/components/)", "", loc)
        funcs[fn] += pcs[a]
        lines[fn][loc] += pcs[a]

    total = sum(pcs.values())
    print(f"{reports} report(s), {total} busy samples (top PCs per report; the tail is not included)\n")
    print(f"{'samples':>8} {'%':>6}  function")
    for fn, c in funcs.most_common(args.top):
        print(f"{c:8} {100.0 * c / total:5.1f}%  {fn}")
        for loc, lc in lines[fn].most_common(args.lines):
            print(f"{'':16}{lc:6}  {loc}")

    if mc_kib:
        # Return addresses point past the call; look up the call instruction itself.
        ras = sorted(mc_kib, key=lambda a: -mc_kib[a])[:args.top]
        out = subprocess.run([args.addr2line, "-f", "-C", "-e", args.elf] + ["0x%x" % (a - 2) for a in ras],
                             capture_output=True, text=True, check=True).stdout.splitlines()
        print(f"\nmemcpy/memmove callers (copies >= 256 bytes), by volume:")
        print(f"{'KiB':>10} {'calls':>9}  caller")
        for i, a in enumerate(ras):
            fn = out[2 * i] if 2 * i < len(out) else "??"
            loc = out[2 * i + 1] if 2 * i + 1 < len(out) else "??:0"
            loc = re.sub(r".*/(external/lba2-classic-community/|components/|esp-idf[^/]*/components/)", "", loc)
            print(f"{mc_kib[a]:10} {mc_calls[a]:9}  {fn}  ({loc})")


if __name__ == "__main__":
    main()
