#!/usr/bin/env python3
"""
VibrantPT Standalone Visual & Frametime Verification CLI
Supports:
  - Unlit / total lighting dropout detection on captured frame bursts
  - Static-camera shadow flicker detection + temporal std-dev heatmap generation
  - HDR buffer NaN / Inf / negative radiance scanning (.npy or raw f16/f32)
  - D3D12 / Streamline / RenderDragon log health scanning
  - Cross-version frametime, 1% low, hitch, and GPU-timestamp pass regression checks
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import re
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image


LOG_ERROR_PATTERNS = [
    ("d3d12_device_removed", re.compile(r"DXGI_ERROR_DEVICE_REMOVED|DEVICE_REMOVED|DEVICE_HUNG", re.I)),
    ("d3d12_validation_error", re.compile(r"D3D12 ERROR:|CORRUPTION:|RESOURCE_BARRIER.*invalid", re.I)),
    ("streamline_error", re.compile(r"slEvaluateFeature.*fail|Streamline.*error|slSetTagForFrame.*fail", re.I)),
    ("gbuffer_handle_loss", re.compile(r"colortex\d.*(lost|null|missing)|RenderDragon.*handle.*(lost|mismatch)", re.I)),
]


def srgb_to_linear(img_01: np.ndarray) -> np.ndarray:
    return np.where(img_01 <= 0.04045, img_01 / 12.92, np.power((img_01 + 0.055) / 1.055, 2.4))


def rgb_to_luma(linear_rgb: np.ndarray) -> np.ndarray:
    return (
        0.2126 * linear_rgb[..., 0]
        + 0.7152 * linear_rgb[..., 1]
        + 0.0722 * linear_rgb[..., 2]
    )


def analyze_frames(
    frames_dir: Path,
    mode: str,
    dropout_drop_pct: float,
    dark_spike_thresh: float,
    flicker_p99_thresh: float,
    flicker_ratio_thresh: float,
    heatmap_out: Path | None,
) -> tuple[dict[str, Any], list[str]]:
    failures: list[str] = []
    paths = sorted(
        p for p in frames_dir.iterdir()
        if p.suffix.lower() in {".png", ".jpg", ".jpeg", ".bmp", ".tga"}
    )
    if len(paths) < 2:
        return {"error": f"Need at least 2 frames in {frames_dir}, found {len(paths)}"}, ["insufficient_frames"]

    luma_frames = []
    mean_lumas = []
    dark_fracs = []
    expected_shape = None

    for p in paths:
        with Image.open(p) as im:
            arr = np.asarray(im.convert("RGB"), dtype=np.float32) / 255.0
        if expected_shape is None:
            expected_shape = arr.shape
        elif arr.shape != expected_shape:
            failures.append(f"resolution_mismatch:{p.name}")
            continue
        luma = rgb_to_luma(srgb_to_linear(arr))
        luma_frames.append(luma)
        mean_lumas.append(float(np.mean(luma)))
        dark_fracs.append(float(np.mean(luma < 0.002)))

    stack = np.stack(luma_frames, axis=0)  # [T, H, W]
    median_luma = float(np.median(mean_lumas))
    median_dark = float(np.median(dark_fracs))

    # 1. Intermittent Total Lighting Dropout Detection
    dropout_frames = []
    for idx, (p, ml, df) in enumerate(zip(paths, mean_lumas, dark_fracs)):
        rel_drop = (median_luma - ml) / max(median_luma, 1e-6)
        dark_spike = df - median_dark
        if rel_drop > dropout_drop_pct or dark_spike > dark_spike_thresh:
            dropout_frames.append({
                "index": idx,
                "file": p.name,
                "mean_luma": round(ml, 6),
                "relative_drop": round(rel_drop, 4),
                "dark_pixel_spike": round(dark_spike, 4),
            })

    if dropout_frames:
        failures.append(f"lighting_dropout_detected:{len(dropout_frames)}_frames")

    # 2. Temporal Shadow Flicker Detection (strict on static camera bursts)
    temporal_std = np.std(stack, axis=0)
    diffs = np.diff(stack, axis=0)
    sign_flips = np.mean((diffs[:-1] * diffs[1:]) < -1e-5, axis=0) if diffs.shape[0] >= 2 else np.zeros_like(temporal_std)
    flicker_energy = temporal_std * (0.5 + 0.5 * sign_flips)

    p99_std = float(np.percentile(temporal_std, 99.0))
    flicker_ratio = float(np.mean(flicker_energy > 0.03))

    if mode == "static":
        if p99_std > flicker_p99_thresh:
            failures.append(f"shadow_flicker_p99:{p99_std:.4f}>{flicker_p99_thresh:.4f}")
        if flicker_ratio > flicker_ratio_thresh:
            failures.append(f"shadow_flicker_area:{flicker_ratio:.4f}>{flicker_ratio_thresh:.4f}")

    # Optional visual variance heatmap PNG for visual-verifier inspection
    if heatmap_out is not None:
        norm = np.clip(temporal_std / max(flicker_p99_thresh * 2.0, 1e-5), 0.0, 1.0)
        r = np.clip(norm * 3.0, 0.0, 1.0)
        g = np.clip(norm * 3.0 - 1.0, 0.0, 1.0)
        b = np.clip(norm * 3.0 - 2.0, 0.0, 1.0)
        heat_rgb = (np.stack([r, g, b], axis=-1) * 255.0).astype(np.uint8)
        heatmap_out.parent.mkdir(parents=True, exist_ok=True)
        Image.fromarray(heat_rgb, mode="RGB").save(heatmap_out)

    return {
        "frame_count": len(luma_frames),
        "mode": mode,
        "median_mean_luma": round(median_luma, 6),
        "min_mean_luma": round(min(mean_lumas), 6),
        "max_mean_luma": round(max(mean_lumas), 6),
        "dropout_frame_count": len(dropout_frames),
        "dropout_frames": dropout_frames[:10],
        "temporal_std_p99": round(p99_std, 6),
        "flicker_pixel_ratio": round(flicker_ratio, 6),
        "heatmap_path": str(heatmap_out) if heatmap_out else None,
    }, failures


def analyze_hdr_dumps(hdr_dir: Path) -> tuple[dict[str, Any], list[str]]:
    failures: list[str] = []
    files = sorted(
        p for p in hdr_dir.iterdir()
        if p.suffix.lower() in {".npy", ".f16", ".f32"}
    )
    results = []
    total_nans = 0
    total_infs = 0
    total_negs = 0

    for p in files:
        if p.suffix.lower() == ".npy":
            arr = np.load(p)
        elif p.suffix.lower() == ".f16":
            arr = np.fromfile(p, dtype=np.float16)
        else:
            arr = np.fromfile(p, dtype=np.float32)

        nans = int(np.isnan(arr).sum())
        infs = int(np.isinf(arr).sum())
        negs = int((arr < -1e-4).sum())
        total_nans += nans
        total_infs += infs
        total_negs += negs
        results.append({"file": p.name, "nan": nans, "inf": infs, "negative": negs})

    if total_nans > 0:
        failures.append(f"hdr_nan_pixels:{total_nans}")
    if total_infs > 0:
        failures.append(f"hdr_inf_pixels:{total_infs}")
    if total_negs > 0:
        failures.append(f"hdr_negative_pixels:{total_negs}")

    return {
        "files_checked": len(files),
        "total_nan": total_nans,
        "total_inf": total_infs,
        "total_negative": total_negs,
        "details": results,
    }, failures


def analyze_logs(log_path: Path) -> tuple[dict[str, Any], list[str]]:
    failures: list[str] = []
    text = log_path.read_text(encoding="utf-8", errors="replace")
    counts: dict[str, int] = {}
    samples: dict[str, list[str]] = {}

    for name, regex in LOG_ERROR_PATTERNS:
        matches = [line.strip() for line in text.splitlines() if regex.search(line)]
        counts[name] = len(matches)
        if matches:
            samples[name] = matches[:5]
            failures.append(f"log_{name}:{len(matches)}")

    return {"counts": counts, "samples": samples}, failures


def compute_perf_stats(timings_csv: Path) -> dict[str, Any]:
    rows: list[dict[str, float]] = []
    with timings_csv.open("r", encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f)
        for row in reader:
            parsed: dict[str, float] = {}
            for k, v in row.items():
                if k and v is not None and v.strip() != "":
                    try:
                        parsed[k.strip()] = float(v)
                    except ValueError:
                        pass
            if "present_ms" in parsed:
                rows.append(parsed)

    if not rows:
        return {"error": f"No valid present_ms rows in {timings_csv}"}

    present = np.array([r["present_ms"] for r in rows], dtype=np.float64)
    sorted_desc = np.sort(present)[::-1]
    n = len(present)
    median_ms = float(np.median(present))
    mean_ms = float(np.mean(present))
    p95_ms = float(np.percentile(present, 95.0))
    p99_ms = float(np.percentile(present, 99.0))
    n_1pct = max(1, math.ceil(n * 0.01))
    n_01pct = max(1, math.ceil(n * 0.001))
    low_1pct_ms = float(np.mean(sorted_desc[:n_1pct]))
    low_01pct_ms = float(np.mean(sorted_desc[:n_01pct]))

    hitch_thresh = max(1.5 * median_ms, median_ms + 4.0)
    hitch_count = int(np.sum(present > hitch_thresh))
    host_hard_stalls = int(np.sum(present > 16.67))

    passes: dict[str, float] = {}
    for col in ("tlas_ms", "rayquery_ms", "dlss_rr_ms", "final_ms", "cpu_predxr_ms", "cpu_dxr_ms", "cpu_present_ms"):
        vals = [r[col] for r in rows if col in r]
        if vals:
            passes[col] = round(float(np.median(vals)), 4)

    has_gpu_breakdown = all(c in rows[0] for c in ("tlas_ms", "rayquery_ms", "dlss_rr_ms", "final_ms"))
    has_cpu_dxr = "cpu_dxr_ms" in rows[0]

    extra_stats: dict[str, Any] = {}
    if has_gpu_breakdown or has_cpu_dxr:
        gpu_totals = np.array(
            [
                r.get("tlas_ms", 0.0) + r.get("rayquery_ms", 0.0) + r.get("dlss_rr_ms", 0.0) + r.get("final_ms", 0.0)
                for r in rows
            ],
            dtype=np.float64,
        )
        cpu_dxr_arr = np.array([r.get("cpu_dxr_ms", 0.0) for r in rows], dtype=np.float64)
        vibrantpt_stalls = int(np.sum((gpu_totals > 16.67) | (cpu_dxr_arr > 16.67)))
        hard_stalls = vibrantpt_stalls
        if has_gpu_breakdown:
            gpu_desc = np.sort(gpu_totals)[::-1]
            extra_stats["vibrantpt_gpu_total_median_ms"] = round(float(np.median(gpu_totals)), 4)
            extra_stats["vibrantpt_gpu_total_p99_ms"] = round(float(np.percentile(gpu_totals, 99.0)), 4)
            extra_stats["vibrantpt_gpu_total_low_1pct_ms"] = round(float(np.mean(gpu_desc[:n_1pct])), 4)
            extra_stats["vibrantpt_gpu_total_max_ms"] = round(float(np.max(gpu_totals)), 4)
        if has_cpu_dxr:
            extra_stats["cpu_dxr_median_ms"] = round(float(np.median(cpu_dxr_arr)), 4)
            extra_stats["cpu_dxr_max_ms"] = round(float(np.max(cpu_dxr_arr)), 4)
        if "cpu_predxr_ms" in rows[0]:
            cpu_pre_arr = np.array([r["cpu_predxr_ms"] for r in rows], dtype=np.float64)
            extra_stats["cpu_predxr_median_ms"] = round(float(np.median(cpu_pre_arr)), 4)
            extra_stats["cpu_predxr_max_ms"] = round(float(np.max(cpu_pre_arr)), 4)
        if "cpu_present_ms" in rows[0]:
            cpu_pres_arr = np.array([r["cpu_present_ms"] for r in rows], dtype=np.float64)
            extra_stats["cpu_present_median_ms"] = round(float(np.median(cpu_pres_arr)), 4)
        extra_stats["vibrantpt_stall_16ms_count"] = vibrantpt_stalls
    else:
        hard_stalls = host_hard_stalls

    res: dict[str, Any] = {
        "sample_frames": n,
        "median_ms": round(median_ms, 4),
        "mean_ms": round(mean_ms, 4),
        "p95_ms": round(p95_ms, 4),
        "p99_ms": round(p99_ms, 4),
        "low_1pct_ms": round(low_1pct_ms, 4),
        "low_01pct_ms": round(low_01pct_ms, 4),
        "hitch_threshold_ms": round(hitch_thresh, 4),
        "hitch_count": hitch_count,
        "hard_stall_16ms_count": hard_stalls,
        "host_present_stall_16ms_count": host_hard_stalls,
        "passes_median_ms": passes,
    }
    res.update(extra_stats)
    return res


def compare_perf_baseline(
    current: dict[str, Any],
    baseline_path: Path,
    median_tol: float,
    tail_tol: float,
    rayquery_tol: float,
) -> tuple[dict[str, Any], list[str]]:
    failures: list[str] = []
    if not baseline_path.exists():
        return {"status": "no_baseline_yet"}, failures

    data = json.loads(baseline_path.read_text(encoding="utf-8"))
    history = data.get("history", [])
    if not history:
        return {"status": "empty_baseline"}, failures

    prev = history[-1]
    prev_stats = prev["stats"]
    deltas: dict[str, Any] = {"compared_against_version": prev["version"]}

    def rel_delta(cur_v: float, prev_v: float) -> float:
        return (cur_v - prev_v) / max(prev_v, 1e-6)

    med_d = rel_delta(current["median_ms"], prev_stats["median_ms"])
    p95_d = rel_delta(current["p95_ms"], prev_stats["p95_ms"])
    p99_d = rel_delta(current["p99_ms"], prev_stats["p99_ms"])
    low1_d = rel_delta(current["low_1pct_ms"], prev_stats["low_1pct_ms"])
    deltas["median_ms_delta_pct"] = round(med_d * 100.0, 2)
    deltas["p95_ms_delta_pct"] = round(p95_d * 100.0, 2)
    deltas["p99_ms_delta_pct"] = round(p99_d * 100.0, 2)
    deltas["low_1pct_ms_delta_pct"] = round(low1_d * 100.0, 2)

    if med_d > median_tol:
        failures.append(f"perf_median_regression:+{med_d*100:.2f}%")
    if p95_d > tail_tol:
        failures.append(f"perf_p95_regression:+{p95_d*100:.2f}%")
    if p99_d > tail_tol:
        failures.append(f"perf_p99_regression:+{p99_d*100:.2f}%")

    has_gpu_both = ("vibrantpt_gpu_total_median_ms" in current and "vibrantpt_gpu_total_median_ms" in prev_stats)
    if has_gpu_both:
        gmed_d = rel_delta(current["vibrantpt_gpu_total_median_ms"], prev_stats["vibrantpt_gpu_total_median_ms"])
        gmax_d = rel_delta(current["vibrantpt_gpu_total_max_ms"], prev_stats["vibrantpt_gpu_total_max_ms"])
        deltas["vibrantpt_gpu_total_median_delta_pct"] = round(gmed_d * 100.0, 2)
        deltas["vibrantpt_gpu_total_max_delta_pct"] = round(gmax_d * 100.0, 2)
        if gmed_d > median_tol:
            failures.append(f"perf_gpu_median_regression:+{gmed_d*100:.2f}%")
        if "vibrantpt_gpu_total_low_1pct_ms" in current and "vibrantpt_gpu_total_low_1pct_ms" in prev_stats:
            glow_d = rel_delta(current["vibrantpt_gpu_total_low_1pct_ms"], prev_stats["vibrantpt_gpu_total_low_1pct_ms"])
            deltas["vibrantpt_gpu_total_low_1pct_delta_pct"] = round(glow_d * 100.0, 2)
            if glow_d > tail_tol:
                failures.append(f"perf_gpu_1pct_low_regression:+{glow_d*100:.2f}%")
        elif gmax_d > tail_tol:
            failures.append(f"perf_gpu_max_regression:+{gmax_d*100:.2f}%")
    else:
        if low1_d > tail_tol:
            failures.append(f"perf_1pct_low_regression:+{low1_d*100:.2f}%")

    if current["hitch_count"] > prev_stats["hitch_count"]:
        failures.append(f"perf_hitch_increase:{current['hitch_count']}>{prev_stats['hitch_count']}")
    if current["hard_stall_16ms_count"] > 0:
        failures.append(f"perf_hard_stall_16ms:{current['hard_stall_16ms_count']}")

    cur_rq = current.get("passes_median_ms", {}).get("rayquery_ms")
    prev_rq = prev_stats.get("passes_median_ms", {}).get("rayquery_ms")
    if cur_rq is not None and prev_rq is not None:
        rq_d = rel_delta(cur_rq, prev_rq)
        deltas["rayquery_ms_delta_pct"] = round(rq_d * 100.0, 2)
        if rq_d > rayquery_tol:
            failures.append(f"perf_rayquery_regression:+{rq_d*100:.2f}%")

    return deltas, failures


def append_baseline(baseline_path: Path, version: str, stats: dict[str, Any]) -> None:
    baseline_path.parent.mkdir(parents=True, exist_ok=True)
    if baseline_path.exists():
        data = json.loads(baseline_path.read_text(encoding="utf-8"))
    else:
        data = {"history": []}
    data["history"].append({
        "version": version,
        "timestamp_utc": datetime.now(timezone.utc).isoformat(),
        "stats": stats,
    })
    baseline_path.write_text(json.dumps(data, indent=2), encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="VibrantPT Autonomous Visual & Performance Verification CLI")
    parser.add_argument("--frames-dir", type=Path, help="Directory of captured burst PNG/JPG frames")
    parser.add_argument("--mode", choices=["static", "pan"], default="static", help="Camera capture mode")
    parser.add_argument("--hdr-dir", type=Path, help="Optional directory of raw HDR dumps (.npy/.f16/.f32)")
    parser.add_argument("--log-file", type=Path, help="Optional mod/D3D12/Streamline log file")
    parser.add_argument("--timings-csv", type=Path, help="CSV with present_ms and optional GPU pass columns")
    parser.add_argument("--baseline", type=Path, default=Path(".agents/perf/baselines.json"))
    parser.add_argument("--update-baseline", type=str, help="If all gates pass, append stats under this version tag")
    parser.add_argument("--heatmap-out", type=Path, help="Optional output PNG for temporal std-dev heatmap")
    parser.add_argument("--out-json", type=Path, help="Write JSON report to this path")
    parser.add_argument("--dropout-drop-pct", type=float, default=0.35)
    parser.add_argument("--dark-spike-thresh", type=float, default=0.25)
    parser.add_argument("--flicker-p99-thresh", type=float, default=0.045)
    parser.add_argument("--flicker-ratio-thresh", type=float, default=0.025)
    parser.add_argument("--median-tol", type=float, default=0.05)
    parser.add_argument("--tail-tol", type=float, default=0.10)
    parser.add_argument("--rayquery-tol", type=float, default=0.07)
    args = parser.parse_args()

    report: dict[str, Any] = {"timestamp_utc": datetime.now(timezone.utc).isoformat()}
    all_failures: list[str] = []

    if args.frames_dir:
        visual_res, f = analyze_frames(
            args.frames_dir,
            args.mode,
            args.dropout_drop_pct,
            args.dark_spike_thresh,
            args.flicker_p99_thresh,
            args.flicker_ratio_thresh,
            args.heatmap_out,
        )
        report["visual"] = visual_res
        all_failures.extend(f)

    if args.hdr_dir:
        hdr_res, f = analyze_hdr_dumps(args.hdr_dir)
        report["hdr"] = hdr_res
        all_failures.extend(f)

    if args.log_file:
        log_res, f = analyze_logs(args.log_file)
        report["logs"] = log_res
        all_failures.extend(f)

    perf_stats: dict[str, Any] | None = None
    if args.timings_csv:
        perf_stats = compute_perf_stats(args.timings_csv)
        report["perf"] = perf_stats
        if "error" in perf_stats:
            all_failures.append("perf_csv_invalid")
        else:
            diff_res, f = compare_perf_baseline(
                perf_stats, args.baseline, args.median_tol, args.tail_tol, args.rayquery_tol
            )
            report["perf_vs_baseline"] = diff_res
            all_failures.extend(f)

    passed = len(all_failures) == 0
    report["verdict"] = "PASS" if passed else "FAIL"
    report["failures"] = all_failures

    if passed and args.update_baseline and perf_stats and "error" not in perf_stats:
        append_baseline(args.baseline, args.update_baseline, perf_stats)
        report["baseline_updated"] = args.update_baseline

    output_text = json.dumps(report, indent=2)
    print(output_text)
    if args.out_json:
        args.out_json.parent.mkdir(parents=True, exist_ok=True)
        args.out_json.write_text(output_text, encoding="utf-8")

    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())