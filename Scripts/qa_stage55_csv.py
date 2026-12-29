"""Stage 5.5 QA: analyze Saved/Profiling/ExoStreamLog.csv (written by UExoChunkSubsystem when Exo.Stream.Log=1).

Usage: python qa_stage55_csv.py [csv_path] [--from <worldTime>] [--to <worldTime>] [--rows]

Prints:
  - frames, duration, avg/p95/p99/p99.9/max frame time, stalls > 33 / > 50 ms (with world time, frame, streamTick)
  - chunk border crossings of the pawn (chunkX/chunkY/chunkZ changes), frames within +-0.5 s of a border
  - pawn speed stats (mean while moving, number of frames speed < 50 cm/s while input walking, longest low-speed run)
  - gateReady false frames and transitions
  - streaming tick stats (avg/max, slow tick count), applied/removed totals
  - growth phase stats (max growingVeg/growingTrees/growingRocks, frames with growth active)
"""
import csv
import sys


def pct(sorted_vals, p):
    if not sorted_vals:
        return 0.0
    i = min(len(sorted_vals) - 1, max(0, int(round(p * (len(sorted_vals) - 1)))))
    return sorted_vals[i]


def main():
    args = sys.argv[1:]
    path = "Saved/Profiling/ExoStreamLog.csv"
    t_from = None
    t_to = None
    show_rows = False
    i = 0
    pos = []
    while i < len(args):
        a = args[i]
        if a == "--from":
            t_from = float(args[i + 1]); i += 2
        elif a == "--to":
            t_to = float(args[i + 1]); i += 2
        elif a == "--rows":
            show_rows = True; i += 1
        else:
            pos.append(a); i += 1
    if pos:
        path = pos[0]
    rows = []
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        rd = csv.DictReader(f)
        for r in rd:
            try:
                t = float(r["worldTime"])
            except Exception:
                continue
            if t_from is not None and t < t_from:
                continue
            if t_to is not None and t > t_to:
                continue
            rows.append(r)
    if not rows:
        print("no rows in", path)
        return
    frames = []
    for r in rows:
        try:
            frames.append((float(r["worldTime"]), float(r["frameMs"]), r))
        except Exception:
            pass
    # skip huge startup stalls > 1000 ms (level load / asset compile) from the frame stats but report them
    startup = [x for x in frames if x[1] > 1000.0]
    norm = [x for x in frames if x[1] <= 1000.0]
    ms = sorted(x[1] for x in norm)
    dur = frames[-1][0] - frames[0][0]
    print("=== %s ===" % path)
    print("rows=%d  world window=%.2f..%.2f s (%.1f s)  frames(<=1000ms)=%d  skipped(startup>1000ms)=%d" % (
        len(frames), frames[0][0], frames[-1][0], dur, len(norm), len(startup)))
    if ms:
        avg = sum(ms) / len(ms)
        print("frame ms: avg=%.2f p50=%.2f p95=%.2f p99=%.2f p99.9=%.2f max=%.2f" % (
            avg, pct(ms, 0.5), pct(ms, 0.95), pct(ms, 0.99), pct(ms, 0.999), ms[-1]))
    st = [float(r["streamTickMs"]) for _, _, r in norm]
    st_sorted = sorted(st)
    print("streamTick ms: avg=%.3f p99=%.3f max=%.2f  slowTicks(logged)=%s" % (
        sum(st) / max(1, len(st)), pct(st_sorted, 0.99), st_sorted[-1] if st_sorted else 0.0, norm[-1][2].get("streamSlowTicks")))
    # stalls
    stalls33 = [x for x in norm if x[1] > 33.0]
    stalls50 = [x for x in norm if x[1] > 50.0]
    stalls25 = [x for x in norm if x[1] > 25.0]
    print("stalls: >25ms=%d  >33ms=%d  >50ms=%d" % (len(stalls25), len(stalls33), len(stalls50)))
    for t, m, r in sorted(stalls50, key=lambda x: -x[1])[:12]:
        print("   STALL %7.1fms @ t=%.2f  streamTick=%s (apply=%s remove=%s refresh=%s poll=%s sched=%s) applied=%s removed=%s pending=%s/%s jobs=%s moving=%s gate=%s speed=%s chunk=(%s,%s,%s) growing=(%s,%s,%s)" % (
            m, t, r["streamTickMs"], r["applyMs"], r["removeMs"], r["refreshMs"], r["pollMs"], r["schedMs"], r["applied"], r["removed"],
            r["pendingApply"], r["pendingRemove"], r["jobs"], r["moving"], r["gateReady"], r["pawnSpeed"], r["chunkX"], r["chunkY"], r["chunkZ"],
            r["growingVeg"], r["growingTrees"], r["growingRocks"]))
    # top non-50 stalls > 25
    for t, m, r in sorted([x for x in norm if 25.0 < x[1] <= 50.0], key=lambda x: -x[1])[:8]:
        print("   slow  %7.1fms @ t=%.2f  streamTick=%s apply=%s remove=%s refresh=%s poll=%s sched=%s applied=%s removed=%s pending=%s/%s jobs=%s moving=%s gate=%s speed=%s chunk=(%s,%s,%s)" % (
            m, t, r["streamTickMs"], r["applyMs"], r["removeMs"], r["refreshMs"], r["pollMs"], r["schedMs"], r["applied"], r["removed"],
            r["pendingApply"], r["pendingRemove"], r["jobs"], r["moving"], r["gateReady"], r["pawnSpeed"], r["chunkX"], r["chunkY"], r["chunkZ"]))

    # chunk border crossings
    borders = []
    prev = None
    for t, m, r in frames:
        c = (r["chunkX"], r["chunkY"], r["chunkZ"])
        if prev is not None and c != prev:
            borders.append((t, prev, c))
        prev = c
    print("chunk borders crossed=%d" % len(borders))
    if borders:
        # frames within +-0.3s of a border
        near = []
        for bt, a, b in borders:
            seg = [x for x in norm if abs(x[0] - bt) <= 0.3]
            if seg:
                worst = max(seg, key=lambda x: x[1])
                near.append((bt, a, b, worst[1], worst[0], worst[2]))
        print("  worst frame within +-0.3s of a border: %.1f ms; mean of per-border worst: %.1f ms" % (
            max(x[3] for x in near) if near else 0.0, sum(x[3] for x in near) / max(1, len(near))))
        for bt, a, b, wm, wt, wr in near:
            if wm > 25.0:
                print("   border t=%.2f (%s,%s,%s)->(%s,%s,%s): worst %.1fms @%.2f streamTick=%s apply=%s remove=%s applied=%s removed=%s pending=%s/%s moving=%s speed=%s" % (
                    bt, a[0], a[1], a[2], b[0], b[1], b[2], wm, wt, wr["streamTickMs"], wr["applyMs"], wr["removeMs"], wr["applied"], wr["removed"],
                    wr["pendingApply"], wr["pendingRemove"], wr["moving"], wr["pawnSpeed"]))
    # pawn speed
    speeds = [float(r["pawnSpeed"]) for _, _, r in frames if float(r["pawnSpeed"]) >= 0.0]
    moving_rows = [r for _, _, r in frames if float(r["pawnSpeed"]) > 150.0]
    print("pawn speed: samples=%d  movingFrames(speed>150)=%d  maxSpeed=%.0f  meanSpeedWhileMoving=%.0f" % (
        len(speeds), len(moving_rows), max(speeds) if speeds else 0.0,
        (sum(float(r["pawnSpeed"]) for r in moving_rows) / len(moving_rows)) if moving_rows else 0.0))
    # low-speed runs while the stream reports moving=1 (player walking): a stop is a run of frames with speed < 40 cm/s
    low_run = 0
    low_runs = []
    low_start = None
    for t, m, r in frames:
        sp = float(r["pawnSpeed"])
        r_moving = r["moving"] == "1"
        if r_moving and sp >= 0.0 and sp < 40.0:
            if low_run == 0:
                low_start = t
            low_run += 1
        else:
            if low_run >= 3:
                low_runs.append((low_start, t, low_run))
            low_run = 0
    if low_run >= 3:
        low_runs.append((low_start, frames[-1][0], low_run))
    print("pawn low-speed runs while stream moving (speed<40 cm/s, >=3 frames): %d" % len(low_runs))
    for a, b, n in low_runs[:12]:
        print("   STOP? t=%.2f..%.2f (%.2fs, %d frames)" % (a, b, b - a, n))
    # gate
    gate_false = [x for x in frames if x[2]["gateReady"] == "0"]
    trans = 0
    prev_g = None
    for t, m, r in frames:
        g = r["gateReady"]
        if prev_g is not None and g != prev_g:
            trans += 1
        prev_g = g
    print("gateReady=0 frames: %d  transitions: %d  last gateReady=%s" % (len(gate_false), trans, frames[-1][2]["gateReady"]))
    # streaming totals
    applied = sum(int(r["applied"]) for _, _, r in frames)
    removed = sum(int(r["removed"]) for _, _, r in frames)
    grow_frames = [x for x in frames if int(x[2]["growingVeg"]) + int(x[2]["growingTrees"]) + int(x[2]["growingRocks"]) > 0]
    print("applied=%d removed=%d  growth frames=%d  max growing=(veg %d, trees %d, rocks %d)" % (
        applied, removed, len(grow_frames),
        max(int(r["growingVeg"]) for _, _, r in frames), max(int(r["growingTrees"]) for _, _, r in frames),
        max(int(r["growingRocks"]) for _, _, r in frames)))
    print("loaded chunks: min=%d max=%d  last=%s; desired last=%s" % (
        min(int(r["loaded"]) for _, _, r in frames), max(int(r["loaded"]) for _, _, r in frames), frames[-1][2]["loaded"], frames[-1][2]["desired"]))
    if show_rows:
        for t, m, r in frames[:60]:
            print("  ", ",".join(r[k] for k in list(r.keys())[:16]))


if __name__ == "__main__":
    main()
