#!/usr/bin/env python3
"""
VibrantPT Offline Benchmark Chart Generator (tools/plot_bench.py)
Generates 3 high-DPI PNG charts from vibrantpt_bench.csv:
  1. frametime_timeline.png
  2. stage_breakdown.png
  3. percentile_cdf.png
"""

import argparse
import csv
import sys
from pathlib import Path


def load_csv(path: Path) -> list[dict[str, float]]:
    rows: list[dict[str, float]] = []
    with path.open("r", encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f)
        for r in reader:
            parsed: dict[str, float] = {}
            for k, v in r.items():
                try:
                    parsed[k] = float(v)
                except (TypeError, ValueError):
                    parsed[k] = 0.0
            rows.append(parsed)
    return rows


def percentile(sorted_vals: list[float], pct: float) -> float:
    if not sorted_vals:
        return 0.0
    idx = min(len(sorted_vals) - 1, max(0, int(round((pct / 100.0) * (len(sorted_vals) - 1)))))
    return sorted_vals[idx]


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Generate high-DPI VibrantPT benchmark charts from vibrantpt_bench.csv"
    )
    parser.add_argument(
        "csv_path",
        nargs="?",
        default=str(Path("build") / "standalone" / "logs" / "vibrantpt_bench.csv"),
        help="Path to vibrantpt_bench.csv (default: build/standalone/logs/vibrantpt_bench.csv)",
    )
    parser.add_argument(
        "--compare",
        type=str,
        default=None,
        help="Optional baseline CSV path to overlay for comparison",
    )
    parser.add_argument(
        "--out",
        type=str,
        default=str(Path("docs") / "audits" / "bench_charts"),
        help="Output directory for PNG charts (default: docs/audits/bench_charts)",
    )
    parser.add_argument(
        "--summary",
        action="store_true",
        help="Print a Markdown summary table (Median/P95/P99/1%%-low/stages & delta vs 15.19 ms Legacy RenderDragon) without requiring matplotlib",
    )
    args = parser.parse_args()

    csv_path = Path(args.csv_path)
    if not csv_path.is_file():
        print(f"Error: CSV file not found: {csv_path}", file=sys.stderr)
        return 1

    rows = load_csv(csv_path)
    if not rows:
        print(f"Error: CSV file is empty: {csv_path}", file=sys.stderr)
        return 1

    if args.summary:
        def med(col: str) -> float:
            return percentile(sorted(r.get(col, 0.0) for r in rows), 50.0)
        s_pres = sorted(r.get("present_ms", 0.0) for r in rows)
        p50 = percentile(s_pres, 50.0)
        p95 = percentile(s_pres, 95.0)
        p99 = percentile(s_pres, 99.0)
        one_pct = (1000.0 / p99) if p99 > 0.05 else 0.0
        delta = p50 - 15.19
        print(f"### VibrantPT Benchmark Summary ({len(rows)} frames) — `{csv_path.name}`")
        print("| Metric | Value |")
        print("| :--- | ---: |")
        print(f"| **Median (`present_ms`)** | **{p50:.2f} ms** ({delta:+.2f} ms vs 15.19 ms Legacy RenderDragon) |")
        print(f"| P95 / P99 (`present_ms`) | {p95:.2f} ms / {p99:.2f} ms |")
        print(f"| 1% Low FPS | {one_pct:.1f} FPS |")
        for col in ("total_vpt_gpu_ms", "actor_skin_ms", "rayquery_ms", "dlss_rr_ms", "c2_trans_ms", "glass_ms", "post_ms", "mojang_pre_ms", "mojang_fwd_ms"):
            print(f"| `{col}` (median) | {med(col):.2f} ms |")
        return 0

    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:
        print("Error: matplotlib is required. Install it with: pip install matplotlib", file=sys.stderr)
        return 1

    base_rows = None
    if args.compare:
        comp_path = Path(args.compare)
        if comp_path.is_file():
            base_rows = load_csv(comp_path)

    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)

    frames = list(range(len(rows)))
    present = [r.get("present_ms", 0.0) for r in rows]
    vpt_gpu = [r.get("total_vpt_gpu_ms", 0.0) for r in rows]
    mojang_fwd = [r.get("mojang_fwd_ms", 0.0) for r in rows]

    # 1. frametime_timeline.png
    fig, ax = plt.subplots(figsize=(12, 5), dpi=180)
    ax.plot(frames, present, label="present_ms", linewidth=1.2, color="#e74c3c")
    ax.plot(frames, vpt_gpu, label="total_vpt_gpu_ms", linewidth=1.1, color="#3498db")
    ax.plot(frames, mojang_fwd, label="mojang_fwd_ms", linewidth=1.0, color="#9b59b6")
    ax.axhline(15.19, color="#2ecc71", linestyle="--", linewidth=1.2, label="Legacy RenderDragon Target (15.19 ms)")
    if base_rows:
        ax.plot(
            range(len(base_rows)),
            [r.get("present_ms", 0.0) for r in base_rows],
            label="Baseline present_ms",
            linewidth=1.0,
            linestyle=":",
            color="#7f8c8d",
        )
    ax.set_title("VibrantPT Frametime Timeline")
    ax.set_xlabel("Frame")
    ax.set_ylabel("Time (ms)")
    ax.grid(True, alpha=0.3)
    ax.legend(loc="upper right")
    fig.tight_layout()
    fig.savefig(out_dir / "frametime_timeline.png")
    plt.close(fig)

    # 2. stage_breakdown.png
    stages = [
        ("unpack_ms", "#f1c40f"),
        ("actor_skin_ms", "#e67e22"),
        ("tlas_ms", "#d35400"),
        ("trans_unpack_ms", "#f39c12"),
        ("b0_ms", "#e74c3c"),
        ("b1_b3_ms", "#c0392b"),
        ("b4v_ms", "#ff7675"),
        ("b4a_ms", "#d63031"),
        ("b4b_ms", "#e84393"),
        ("dlss_rr_ms", "#2ecc71"),
        ("c2_trans_ms", "#00cec9"),
        ("hdr_blit_ms", "#0984e3"),
        ("glass_ms", "#74b9ff"),
        ("post_ms", "#2980b9"),
        ("prehud_ms", "#636e72"),
        ("mojang_pre_ms", "#a29bfe"),
        ("mojang_fwd_ms", "#6c5ce7"),
    ]
    med_vals = [percentile(sorted(r.get(k, 0.0) for r in rows), 50.0) for k, _ in stages]
    p95_vals = [percentile(sorted(r.get(k, 0.0) for r in rows), 95.0) for k, _ in stages]

    fig, ax = plt.subplots(figsize=(12, 4.5), dpi=180)
    left_med = 0.0
    left_p95 = 0.0
    for (name, color), mv, pv in zip(stages, med_vals, p95_vals):
        ax.barh(["Median (P50)", "P95"], [mv, pv], left=[left_med, left_p95], color=color, label=name)
        left_med += mv
        left_p95 += pv
    ax.set_title("VibrantPT Stage Breakdown (Median vs P95)")
    ax.set_xlabel("GPU Stage Time (ms)")
    ax.grid(True, axis="x", alpha=0.3)
    ax.legend(loc="center left", bbox_to_anchor=(1.01, 0.5), fontsize=8, ncol=1)
    fig.tight_layout()
    fig.savefig(out_dir / "stage_breakdown.png")
    plt.close(fig)

    # 3. percentile_cdf.png
    s_pres = sorted(present)
    p50 = percentile(s_pres, 50.0)
    p95 = percentile(s_pres, 95.0)
    p99 = percentile(s_pres, 99.0)
    one_pct_low = (1000.0 / p99) if p99 > 0.05 else 0.0
    cdf_y = [(i + 1) / len(s_pres) * 100.0 for i in range(len(s_pres))]

    fig, ax = plt.subplots(figsize=(10, 5), dpi=180)
    ax.plot(s_pres, cdf_y, linewidth=1.8, color="#2980b9", label="Current Run")
    if base_rows:
        sb = sorted(r.get("present_ms", 0.0) for r in base_rows)
        by = [(i + 1) / len(sb) * 100.0 for i in range(len(sb))]
        ax.plot(sb, by, linewidth=1.4, linestyle="--", color="#7f8c8d", label="Baseline")
    ax.axvline(15.19, color="#2ecc71", linestyle="--", linewidth=1.1, label="15.19 ms Target")
    box_text = f"P50: {p50:.2f} ms\nP95: {p95:.2f} ms\nP99: {p99:.2f} ms\n1% Low: {one_pct_low:.1f} FPS"
    ax.text(
        0.97, 0.15, box_text, transform=ax.transAxes,
        ha="right", va="bottom",
        bbox=dict(boxstyle="round,pad=0.5", facecolor="#f8f9fa", edgecolor="#bdc3c7"),
        fontsize=9, family="monospace",
    )
    ax.set_title("VibrantPT Frametime Percentile CDF")
    ax.set_xlabel("present_ms")
    ax.set_ylabel("Cumulative Percentage (%)")
    ax.grid(True, alpha=0.3)
    ax.legend(loc="upper left")
    fig.tight_layout()
    fig.savefig(out_dir / "percentile_cdf.png")
    plt.close(fig)

    print(f"[PLOT OK] Wrote 3 charts to {out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
