"""Summarize E1682 controlled desktop runs. Uses only Python's standard library."""
import bisect
import csv
import json
import math
import statistics
import sys
from collections import Counter
from pathlib import Path


def rows(path, skip=0):
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.reader(stream)
        for _ in range(skip):
            next(reader)
        return [[int(x) for x in row] for row in reader if row]


def p95(values):
    return round(sorted(values)[math.ceil(len(values) * .95)-1], 2) if values else None


def changes(data, column):
    return [row for i, row in enumerate(data) if not i or row[column] != data[i-1][column]]


def edge_stats(visible, freq):
    gaps = [(b[0]-a[0])*1000/freq for a,b in zip(visible, visible[1:])]
    return {
        "visible_updates": len(visible), "visible_gap_p95_ms": p95(gaps),
        "visible_gap_max_ms": round(max(gaps), 2), "visible_gaps_over_50_ms": sum(x > 50 for x in gaps),
    }


def stack_counts(path, requests, freq):
    """Count each CPU timestamp once per module, only during submissions longer than 50 ms."""
    slow = [(a,b) for a,b,*_ in requests if (b-a)*1000 > freq*50]
    starts = [a for a,_ in slow]
    samples = {}
    first_hits = Counter()
    with path.open(encoding="utf-8-sig",newline="") as stream:
        for timestamp,kind,*frames in csv.reader(stream):
            if kind != "P":
                continue
            t = int(timestamp)
            n = bisect.bisect_right(starts,t)-1
            if n >= 0 and t <= slow[n][1]:
                names = {frame.split("+",1)[0] for frame in frames if "+" in frame}
                if t not in samples:
                    first_hits.update(names)
                samples.setdefault(t,set()).update(names)
    totals = Counter(module for stack in samples.values() for module in stack)
    return {"slow_calls":len(slow), "cpu_samples":len(samples), "module_hits":dict(totals.most_common(16)),
            "first_record_hits":dict(first_hits.most_common(16))}


def analyze(run):
    prefix = run.name.removesuffix(".run.csv")
    def related(suffix):
        return run.with_name(prefix + suffix)
    with run.open(encoding="utf-8-sig") as stream:
        config = next(csv.reader(stream))
    freq, start, release, restored, end, dpi = map(int, config[:6])
    def ms(ticks):
        return 1000 * ticks / freq
    def intervals(data):
        return [ms(b[0]-a[0]) for a, b in zip(data, data[1:])]
    metadata = json.loads(related(".metadata.json").read_text(encoding="utf-8-sig"))
    if not start < release <= restored <= end or ms(release-start) < 10000:
        raise RuntimeError(f"Short run or missing release for {prefix}")
    requests = rows(related(".requests.csv"))
    samples = [row for row in rows(related(".desktop.csv")) if start <= row[0] <= release]
    frames = [row for row in rows(related(".dxgi.csv"), 1) if start <= row[0] <= release]
    valid = [row for row in frames if row[2] >= 0 and row[3] == 0x192029]
    if len(valid) < 20 or len(valid) < .9 * len(frames):
        raise RuntimeError(f"Insufficient visible frames for {prefix}: {len(valid)} of {len(frames)}")
    geometry = changes(samples, slice(2,4))
    visible = changes(valid, 2)
    if len(visible)<10:
        raise RuntimeError(f"No reliable moving edge for {prefix}")
    if len(requests)<2 or len(geometry)<2:
        raise RuntimeError(f"Missing requests or geometry for {prefix}")
    times = [r[0] for r in requests]
    lag = [abs(r[2]-requests[max(0, bisect.bisect_right(times,r[0])-1)][2]) for r in visible]
    result = {
        "test":prefix, "dpi":dpi, "duration_ms":round(ms(release-start),2),
        "requests":len(requests), "set_size_call_p95_ms":p95([ms(r[1]-r[0]) for r in requests]) if config[7]=="Submit" else None,
        "geometry_updates":len(geometry), "geometry_gap_p95_ms":p95(intervals(geometry)),
        "sampled_frames":len(frames), "valid_frames":len(valid),
        **edge_stats(visible, freq), "edge_distance_p95_px":p95(lag),
        "capture_lag_p95_ms":p95([ms(r[1]-r[0]) for r in valid]),
        "accumulated":sum(max(0,r[4]-1) for r in valid),
        "release_region_ms":round(ms(restored-release),2) if restored else None,
        "process_cpu_ms":metadata["cpuMs"], "peak_set_mib":round(metadata["peakWorkingSet"]/2**20,2),
    }
    if related(".ui.csv").exists():
        items = rows(related(".ui.csv"), 1)
        if not items or metadata.get("ui") is False:
            raise RuntimeError(f"Invalid UI probe for {prefix}")
        result["ui_cpu_ms"] = round(int(related(".ui.csv.cpu").read_text(encoding="ascii"))/10000, 2)
        for msg, label in ((5,"size"), (15,"paint"), (133,"ncpaint"), (71,"pos_changed"), (0x80c5,"ui_submit")):
            durations = [ms(b-a) for i,a,b,_,control in items if i == msg and control == -1 and start <= a <= release]
            result[label+"_count"] = len(durations)
            result[label+"_p95_ms"] = p95(durations)
    elif metadata.get("ui"):
        raise RuntimeError(f"Missing UI probe for {prefix}")
    if related(".stacks.csv").exists() and config[7]=="Submit":
        submissions = (sorted((a,b) for i,a,b,_,control in items if i==0x80c5 and control==-1)
                       if metadata.get("ui") else requests)
        counts = stack_counts(related(".stacks.csv"), submissions, freq)
        counts["scope"] = "UI thread" if metadata.get("ui") else "driver"
        related(".hotspots.json").write_text(json.dumps(counts,indent=2,sort_keys=True)+"\n",encoding="utf-8")
    return result


if __name__ == "__main__":
    folder = Path(sys.argv[1])
    results = [analyze(path) for path in sorted(folder.glob("*.run.csv"))]
    if not results:
        raise SystemExit("No runs")
    with (folder / "summary.csv").open("w", encoding="utf-8-sig", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(dict.fromkeys(k for row in results for k in row)))
        writer.writeheader()
        writer.writerows(results)
    for key in sorted({r["test"].rsplit("-",1)[0] for r in results}):
        group = [x for x in results if x["test"].rsplit("-",1)[0] == key]
        medians = {k:statistics.median(x[k] for x in group) for k in group[0]
                   if k!="test" and all(x.get(k) is not None for x in group)}
        print(key, len(group), json.dumps(medians))
