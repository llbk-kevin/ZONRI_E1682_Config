"""Verify the archived matrix and mouse timing pair without hardware or a Windows desktop."""
import csv
import json
import statistics
from pathlib import Path

from summarize import edge_stats

ASSETS = Path(__file__).resolve().parents[2] / "docs/development/resize-assets"


def csv_rows(name):
    with (ASSETS/name).open(encoding="utf-8-sig", newline="") as stream:
        return list(csv.DictReader(stream))


def verify():
    runs = csv_rows("matrix-runs.csv")
    matrix = json.loads((ASSETS/"matrix-summary.json").read_text(encoding="utf-8-sig"))
    if len(matrix) != 12 or len(runs) != 72:
        raise ValueError("Expected four curves, three modes, three rounds and two builds")
    for entry in matrix:
        for build, name in (("base", "baseline"), ("final", "revised")):
            group = [row for row in runs if row["version"] == build and
                     row["profile"] == entry["profile"] and row["mode"] == entry["mode"]]
            if sorted(r["run"] for r in group) != ["1","2","3"]:
                raise ValueError(f"Missing or duplicate trial in {name}")
            for key, expected in entry[name].items():
                if key == "runs":
                    value = len(group)
                elif key == "visibleRuns":
                    value = sum(bool(r["visible"]) for r in group)
                else:
                    data = [float(r[key]) for r in group if r[key]]
                    aggregate = max if key in ("visMax", "layoutMax") else statistics.median
                    value = round(aggregate(data), 2) if data else None
                if value != expected:
                    raise ValueError(f"{build} {entry['profile']} {entry['mode']} {key}: {value} != {expected}")
    print("All 72 historical runs reproduce the 12 published matrix rows.")
    mouse = csv_rows("mouse-edges.csv")
    for name, expected in (("base",131.31), ("final",172.16)):
        frames = [(int(r["ticks_100ns"]), int(r["right_px"])) for r in mouse if r["version"] == name]
        if len(frames)!=97 or any(a[0]>=b[0] or a[1]==b[1] for a,b in zip(frames,frames[1:])):
            raise ValueError(f"Invalid edge samples for {name}")
        summary = edge_stats(frames, 10_000_000)
        if summary["visible_gap_p95_ms"] != expected:
            raise ValueError(f"Mouse sample mismatch for {name}: {summary}")
        print(name, summary)


if __name__ == "__main__":
    verify()
