#!/usr/bin/env python3
"""
inspect_vv_gbuffer.py - Extract & disassemble DXBC/DXIL shaders from Mojang's
Vibrant Visuals .material.bin files to decode G-buffer channel packing.
"""

from __future__ import annotations

import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

MATERIALS_DIR = Path(r"C:\XboxGames\Minecraft for Windows\Content\data\renderer\materials")
DXC_PATH = Path(r"C:\VulkanSDK\1.4.363.0\Bin\dxc.exe")

TARGET_MATERIALS = [
    "DeferredMixedResolutionSurfaceRadiance.material.bin",
    "DeferredMixedResolutionLightingPrepass.material.bin",
    "DeferredIndirectSpecular.material.bin",
    "DeferredShadingBase.material.bin",
]


def find_dxbc_containers(data: bytes) -> list[tuple[int, bytes]]:
    containers = []
    pos = 0
    while True:
        idx = data.find(b"DXBC", pos)
        if idx == -1:
            break
        if idx + 32 <= len(data):
            total_size, chunk_count = struct.unpack_from("<II", data, idx + 24)
            if 32 <= total_size <= len(data) - idx and 1 <= chunk_count <= 64:
                blob = data[idx : idx + total_size]
                containers.append((idx, blob))
                pos = idx + total_size
                continue
        pos = idx + 4
    return containers


def parse_dxbc_chunks(blob: bytes) -> dict[str, bytes]:
    chunk_count = struct.unpack_from("<I", blob, 28)[0]
    chunks: dict[str, bytes] = {}
    for i in range(chunk_count):
        off = struct.unpack_from("<I", blob, 32 + i * 4)[0]
        if off + 8 <= len(blob):
            tag = blob[off : off + 4].decode("ascii", "replace")
            sz = struct.unpack_from("<I", blob, off + 4)[0]
            chunks[tag] = blob[off + 8 : off + 8 + sz]
    return chunks


def extract_strings_from_dxbc(blob: bytes) -> list[str]:
    return [
        m.group().decode("ascii", "ignore")
        for m in re.finditer(rb"s_[A-Za-z0-9_]+|[A-Za-z0-9_]*GBuffer[A-Za-z0-9_]*|SceneDepth|ColorMetalness|Emissive|Normal|Roughness", blob)
    ]


def dumpbin_dxbc(blob: bytes, tmp_dir: Path, name: str) -> str:
    p = tmp_dir / f"{name}.dxbc"
    p.write_bytes(blob)
    res = subprocess.run(
        [str(DXC_PATH), "-dumpbin", str(p)],
        capture_output=True,
        text=True,
        timeout=15,
    )
    return res.stdout if res.returncode == 0 else f"[dxc rc={res.returncode}] {res.stderr[:300]}"


def main() -> int:
    if not MATERIALS_DIR.exists():
        print(f"ERROR: {MATERIALS_DIR} not found")
        return 1

    deferred_files = sorted(
        p.name for p in MATERIALS_DIR.iterdir()
        if ("Deferred" in p.name or "GBuffer" in p.name) and p.name.endswith(".material.bin")
    )
    print(f"Matching *Deferred*/*GBuffer* files ({len(deferred_files)}):")
    for f in deferred_files:
        print(f"  - {f}")

    # Check if RenderChunk* has any deferred variants
    rc_files = sorted(p.name for p in MATERIALS_DIR.iterdir() if "RenderChunk" in p.name)
    print(f"\nMatching *RenderChunk* files ({len(rc_files)}):")
    for f in rc_files:
        print(f"  - {f}")

    with tempfile.TemporaryDirectory() as td:
        tmp_dir = Path(td)
        for mat_name in TARGET_MATERIALS:
            mat_path = MATERIALS_DIR / mat_name
            if not mat_path.exists():
                print(f"\n[SKIP] {mat_name} not found")
                continue
            data = mat_path.read_bytes()
            containers = find_dxbc_containers(data)
            print(f"\n=== {mat_name} ({len(data)} bytes, {len(containers)} DXBC containers) ===")

            # Print unique shader resource-like strings in the material.bin
            mat_strs = sorted(set(extract_strings_from_dxbc(data)))
            if mat_strs:
                print("  Material strings:", ", ".join(mat_strs[:40]))

            dumped = 0
            for idx, (off, blob) in enumerate(containers):
                chunks = parse_dxbc_chunks(blob)
                tags = list(chunks.keys())
                has_dxil = "DXIL" in chunks or "ILDB" in chunks
                if not has_dxil:
                    continue
                asm = dumpbin_dxbc(blob, tmp_dir, f"{mat_name}_{idx}")
                # Filter for SRV bindings and pixel/compute shader headers
                srv_lines = [ln.strip() for ln in asm.splitlines() if ("SRV" in ln or "Resource bind" in ln or "s_" in ln or "texture" in ln.lower() or "t0" in ln or "t1" in ln or "t2" in ln or "t3" in ln or "t4" in ln) and not ln.strip().startswith(";")]
                # Also look for resource bind table in comments (DXC prints "; Resource Bindings:" table)
                lines = asm.splitlines()
                bind_block = []
                in_bind = False
                for ln in lines:
                    if "; Resource Bindings:" in ln:
                        in_bind = True
                    if in_bind:
                        bind_block.append(ln)
                        if ln.strip() == ";" and len(bind_block) > 3:
                            in_bind = False
                if bind_block:
                    print(f"\n  [Container #{idx} @ 0x{off:X}, chunks={tags}]")
                    for bl in bind_block[:35]:
                        print("   ", bl)
                    # Check if this shader samples G-buffer textures (has lshr / and / uitofp / f16tof32 or textureLoad/Sample)
                    interesting = [
                        ln for ln in lines
                        if any(op in ln for op in ("lshr", "shl", "and i32", "uitofp", "sample", "textureLoad", "createHandle", "extractvalue", "f16tof32", "ubfe"))
                    ]
                    if interesting and dumped < 6:
                        dumped += 1
                        out_txt = tmp_dir / f"{mat_name}_{idx}.ll"
                        print(f"    -> Interesting ops ({len(interesting)} lines); saving full DXIL disasm to {mat_name}_{idx}.txt")
                        # Save full disasm to scratch so we can inspect it
                        scratch_dir = Path(r"C:\Users\kaize\.gemini\antigravity-cli\brain\1e6f0702-73e9-4a1c-87f2-d6a620dd0869\scratch\vv_dxil")
                        scratch_dir.mkdir(parents=True, exist_ok=True)
                        (scratch_dir / f"{mat_name}_{idx}.dxil.txt").write_text(asm, encoding="utf-8", errors="replace")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
