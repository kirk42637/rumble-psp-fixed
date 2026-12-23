#!/usr/bin/env python3
"""Summarizes a log.txt from the console: version, FPS per track and warnings. Usage: fps_summary.py log.txt [log_previous.txt ...]"""
import collections
import re
import sys

NUMS = {"logic": r"lógica ([\d.]+)", "drawing": r"cadena ([\d.]+)"}


def main():
    for path in sys.argv[1:]:
        track, tracks, head, bad = None, collections.OrderedDict(), [], []
        for l in open(path, encoding="utf-8", errors="replace"):
            if l.startswith(("Rumble PSP", "firmware")):
                head.append(l.strip())
            if re.match(r"\[fallo|\[espera|finitos:", l) and len(bad) < 10:
                bad.append(l.strip()[:160])
            if m := re.search(r"\\([A-Z0-9]+)\.TRK", l):
                track = m[1]
            if not track or track.startswith("FE"):
                continue
            t = tracks.setdefault(track, collections.defaultdict(list))
            if m := re.search(r"fps: ([\d.]+) \(carrera", l):
                t["fps"].append(float(m[1]))
            if l.startswith("perfil: cuadro"):
                for k, pat in NUMS.items():
                    if m := re.search(pat, l):
                        t[k].append(float(m[1]))
        print(f"== {path}", *head, sep="\n")
        print("track    samples   mean    min at 30    logic drawing (ms)")
        for name, t in tracks.items():
            if f := t["fps"]:
                avg = lambda k: sum(t[k]) / len(t[k]) if t[k] else 0
                print(f"{name:7} {len(f):8} {sum(f) / len(f):6.1f} {min(f):6.1f} {100 * sum(v >= 29.5 for v in f) // len(f):4}% "
                      f"{avg('logic'):8.1f} {avg('drawing'):7.1f}")
        print(*bad, sep="\n")


if __name__ == "__main__":
    main()
