"""Stage 5.5 QA log analysis helpers.

Usage:
  python qa_stage55_log.py around <log> <start_clock> <end_clock> [max_lines]
      print log lines whose [HH.MM.SS:mmm] timestamp falls in [start_clock, end_clock], e.g. 14.05.18 14.05.23
  python qa_stage55_log.py perf <log> [from_clock] [to_clock]
      print ExoPerf summary rows (and aggregate max frame / spikes)
  python qa_stage55_log.py stream <log> [from_clock] [to_clock]
      streaming diagnostics summary: applies (max apply ms, mesh/veg/water), slow ticks, gate transitions,
      tree/rock/veg ticks, and the wall-clock gaps > 40 ms between consecutive log lines.
"""
import re
import sys
from datetime import datetime

TS_RE = re.compile(r"^\[(\d{4}\.\d{2}\.\d{2})-(\d{2}\.\d{2}\.\d{2}:\d{3})\]")


def clock_of(line):
    m = TS_RE.match(line)
    return m.group(2) if m else None


def tsec(clock):
    # "14.05.18:123" -> seconds
    hh, mm, rest = clock.split(".")
    ss, ms = rest.split(":")
    return int(hh) * 3600 + int(mm) * 60 + int(ss) + int(ms) / 1000.0


def lines_in(path, start=None, end=None):
    out = []
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for ln in f:
            c = clock_of(ln)
            if c is None:
                continue
            if start and c < start:
                continue
            if end and c > end:
                continue
            out.append((c, ln.rstrip("\n")))
    return out


def cmd_around(path, start, end, max_lines=200):
    for c, ln in lines_in(path, start, end)[:max_lines]:
        print(ln[:300])


PERF_RE = re.compile(r"t=([\d.]+)s .*?frames=(\d+) avg=([\d.]+) ms .*?p95=([\d.]+) p99\.9=([\d.]+) max=([\d.]+) ms \| spikes>16\.7=(\d+) >25=(\d+) >33=(\d+) \| GT=([\d.]+) RT=([\d.]+) RHIT=([\d.]+)")


def cmd_perf(path, start=None, end=None):
    worst = []
    tot = 0
    for c, ln in lines_in(path, start, end):
        if "ExoPerf:" not in ln:
            continue
        m = PERF_RE.search(ln)
        if not m:
            continue
        tot += 1
        t = float(m.group(1))
        mx = float(m.group(6))
        s25 = int(m.group(8))
        s33 = int(m.group(9))
        worst.append((mx, t, ln))
    for mx, t, ln in sorted(worst, key=lambda x: -x[0])[:8]:
        print("MAX %6.2f ms @ t=%ss clock=%s" % (mx, t, clock_of(ln)))
        print("   ", ln.split("ExoPerf: ", 1)[-1][:240])
    print("rows=%d" % tot)


def cmd_stream(path, start=None, end=None):
    applies = []
    slow = 0
    gate = []
    trees = []
    rocks = []
    veg = []
    prev_c = None
    prev_t = None
    gaps = []
    others = []
    for c, ln in lines_in(path, start, end):
        sec = tsec(c)
        if prev_t is not None and sec - prev_t > 0.040:
            gaps.append((sec - prev_t, c, ln))
        prev_t = sec
        if "ExoStreamApply:" in ln:
            m = re.search(r"coord=\((-?\d+),(-?\d+),(-?\d+)\) LOD=(\d+) gen=(\d) dist=(\d+)m col=(\d) tris=(\d+) \| job gen=([\d.]+) mesh=([\d.]+) veg=([\d.]+) ms \| apply=([\d.]+)ms \(mesh=([\d.]+) veg=([\d.]+) water=([\d.]+)\)", ln)
            if m:
                applies.append((float(m.group(12)), float(m.group(13)), float(m.group(14)), float(m.group(15)), ln))
        elif "ExoStreamSlowTick" in ln:
            slow += 1
        elif "ExoStreamGate" in ln:
            gate.append(ln)
        elif "ExoStreamTrees" in ln:
            trees.append(ln)
        elif "ExoStreamRocks" in ln:
            rocks.append(ln)
        elif "ExoStreamVeg" in ln:
            veg.append(ln)
    print("applies=%d  max apply=%.2f ms  max mesh=%.2f  max veg=%.2f  max water=%.2f" % (
        len(applies), max([a[0] for a in applies], default=0), max([a[1] for a in applies], default=0),
        max([a[2] for a in applies], default=0), max([a[3] for a in applies], default=0)))
    for a in sorted(applies, key=lambda x: -x[0])[:8]:
        print("  APPLY %6.2fms (mesh %5.2f veg %5.2f water %5.2f) %s" % (a[0], a[1], a[2], a[3], a[4][a[4].find("coord="):][:150]))
    # apply sum per second bucket by clock
    print("slow ticks=%d  tree logs=%d  rock logs=%d  veg logs=%d  gate logs=%d" % (slow, len(trees), len(rocks), len(veg), len(gate)))
    for g in gate[:12]:
        print("  GATE", g[g.find("ExoStreamGate"):][:220])
    tms = []
    for t in trees:
        m = re.search(r"tick=([\d.]+)ms built=(\d+) lastChunkGen=([\d.]+)ms", t)
        if m:
            tms.append((float(m.group(1)), float(m.group(3)), t))
    for x in sorted(tms, key=lambda x: -x[0])[:6]:
        print("  TREE", x[2][x[2].find("ExoStreamTrees:"):][:200])
    rms = []
    for t in rocks:
        m = re.search(r"tick=([\d.]+)ms", t)
        if m:
            rms.append((float(m.group(1)), t))
    for x in sorted(rms, key=lambda x: -x[0])[:4]:
        print("  ROCK", x[1][x[1].find("ExoStreamRocks:"):][:200])
    for t in veg[:8]:
        print("  VEG", t[t.find("ExoStreamVeg:"):][:200])
    print("largest log gaps (>40 ms, includes quiet periods):")
    for g in sorted(gaps, key=lambda x: -x[0])[:10]:
        print("  gap %.0f ms ending %s | %s" % (g[0] * 1000.0, g[1], g[2].split("]Log")[-1][:140]))


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "around":
        cmd_around(sys.argv[2], sys.argv[3], sys.argv[4], int(sys.argv[5]) if len(sys.argv) > 5 else 200)
    elif cmd == "perf":
        cmd_perf(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None, sys.argv[4] if len(sys.argv) > 4 else None)
    elif cmd == "stream":
        cmd_stream(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None, sys.argv[4] if len(sys.argv) > 4 else None)
