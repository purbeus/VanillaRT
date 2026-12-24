#!/usr/bin/env python3
"""
port_bedrock_offsets.py - Offline Bedrock RVA, AOB signature & struct offset porter for VibrantPT (w26).
Pure Python 3 stdlib; zero external dependencies.
"""

from __future__ import annotations

import bisect
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Optional, Tuple


def auto_locate_bedrock_exe() -> Optional[Path]:
    cands: List[Path] = []
    wa = Path(r"C:\Program Files\WindowsApps")
    if wa.is_dir():
        for d in sorted(wa.glob("Microsoft.MinecraftUWP_*_x64__*"), reverse=True):
            p = d / "Minecraft.Windows.exe"
            if p.is_file():
                cands.append(p)
    xb = Path(r"C:\XboxGames\Minecraft for Windows\Content\Minecraft.Windows.exe")
    if xb.is_file():
        cands.append(xb)
    return cands[0] if cands else None


def verify_actor_prepass_material(exe_path: Optional[Path] = None) -> int:
    exe = exe_path or auto_locate_bedrock_exe()
    if exe is None or not exe.is_file():
        print("[ACTOR_PREPASS] ERROR: Could not locate Minecraft.Windows.exe", file=sys.stderr)
        return 1
    mat = exe.parent / "data" / "renderer" / "materials" / "ActorPrepass.material.bin"
    if not mat.is_file():
        print(f"[ACTOR_PREPASS] ERROR: Missing {mat}", file=sys.stderr)
        return 1
    dxc = Path(r"C:\VulkanSDK\1.4.363.0\Bin\dxc.exe")
    if not dxc.is_file():
        vk = os.environ.get("VULKAN_SDK", "")
        if vk:
            dxc = Path(vk) / "Bin" / "dxc.exe"
    if not dxc.is_file():
        print("[ACTOR_PREPASS] ERROR: dxc.exe not found", file=sys.stderr)
        return 1

    buf = mat.read_bytes()
    o = 0
    seen = set()
    reg24 = 0
    reg28 = 0
    other = 0
    while o < len(buf):
        idx = buf.find(b"DXBC", o)
        if idx < 0 or idx + 32 > len(buf):
            break
        sz = struct.unpack_from("<I", buf, idx + 24)[0]
        if sz < 64 or idx + sz > len(buf):
            o = idx + 4
            continue
        blob = buf[idx : idx + sz]
        digest = blob[4:20].hex()
        ccnt = struct.unpack_from("<I", blob, 28)[0]
        has_dxil = any(
            co + 4 <= len(blob) and blob[co : co + 4] == b"DXIL"
            for co in (
                struct.unpack_from("<I", blob, 32 + ci * 4)[0]
                for ci in range(min(ccnt, 64))
                if 32 + ci * 4 + 4 <= len(blob)
            )
        )
        if has_dxil and digest not in seen:
            seen.add(digest)
            tf = Path(tempfile.gettempdir()) / f"ap_ver_{digest}.dxbc"
            tf.write_bytes(blob)
            try:
                out = subprocess.check_output([str(dxc), "-dumpbin", str(tf)], text=True, errors="replace")
            finally:
                tf.unlink(missing_ok=True)
            if "; Vertex Shader" in out[:3000]:
                m_b = re.search(r"Bones;\s*;\s*Offset:\s*(\d+)", out)
                if m_b:
                    off = int(m_b.group(1))
                    if off == 384:
                        reg24 += 1
                    elif off == 448:
                        reg28 += 1
                    else:
                        other += 1
                        print(f"[ACTOR_PREPASS] WARN: Unexpected Bones offset {off} in VS {digest[:12]}")
        o = idx + sz

    print(f"[ACTOR_PREPASS OK] {mat}: non-MV reg24(384)={reg24}, deferred-MV reg28(448)={reg28}, unexpected={other}")
    if other > 0 or (reg24 + reg28) == 0:
        return 1
    return 0


BINARIES = [
    ("1.26.60.5", Path(r"C:\Users\kaize\AppData\Local\LeviLauncher\Instances\1.26.60.05\Minecraft.Windows.exe")),
    ("1.26.65.1", Path(r"C:\XboxGames\Minecraft for Windows\Content\Minecraft.Windows.exe")),
    ("1.26.7003.0", Path(r"C:\Program Files\WindowsApps\Microsoft.MinecraftUWP_1.26.7003.0_x64__8wekyb3d8bbwe\Minecraft.Windows.exe")),
    ("1.26.7101.0", Path(r"C:\Program Files\WindowsApps\Microsoft.MinecraftUWP_1.26.7101.0_x64__8wekyb3d8bbwe\Minecraft.Windows.exe")),
]

# Compiler-verified struct field offsets & vtable indices from legacy-loader 26.60.12 headers (dump_offsets.exe).
VERIFIED_STRUCTS_26_60 = {
    "LevelRendererPlayer": {
        "mCameraPos": 1612,
        "mCameraTargetPos": 1624,
        "mDimension": 2440,
    },
    "LevelRendererCamera": {
        "mCameraPos": 1612,
        "mWorldSpaceCamera": 1848,
        "mDimension": 2440,
    },
    "ViewRenderObject": {
        "mViewData": 0,
    },
    "ViewRenderData": {
        "mCameraPos": 0,
        "mCameraTargetPos": 12,
        "mIsShadowPass": 135,
    },
    "mce::Camera": {
        "viewMatrixStack": 0,
        "projectionMatrixStack": 128,
        "mPosition": 292,
        "mAspectRatio": 304,
        "mFov": 308,
        "mZNear": 312,
        "mZFar": 316,
    },
    "MatrixStack": {
        "stack": 0,
    },
    "Dimension": {
        "mLevel": 192,
        "mWeather": 488,
        "mActorIDEntityIDMap": 528,
        "getDimensionId_vidx": 3,
        "getBlockSourceFromMainChunkSource_vidx": 13,
    },
    "Weather": {
        "mRainLevel": 56,
        "mLightningLevel": 68,
    },
    "BlockSource": {
        "mChunkSource": 40,
    },
    "RenderChunkBuilder": {
        "mLocalSource": 40,
    },
    "RenderChunkGeometry": {
        "mPosition": 52,
    },
    "ChunkSource": {
        "getExistingChunk_vidx": 3,
    },
    "LevelChunk": {
        "mMin": 96,
        "mMax": 108,
    },
    "Block": {
        "mBlockType": 104,
        "mCachedComponentData": 112,
        "mSerializationId": 240,
    },
    "BlockType": {
        "mNameInfo": 144,
    },
}


VERIFIED_STRUCTS_26_70 = {
    **VERIFIED_STRUCTS_26_60,
    "LevelRendererPlayer": {
        "mCameraPos": 1620,
        "mCameraTargetPos": 1632,
        "mDimension": 2448,
    },
    "LevelRendererCamera": {
        "mCameraPos": 1620,
        "mWorldSpaceCamera": 1856,
        "mDimension": 2448,
    },
    "ILevel": {
        "getTime_vidx": 133,
    },
}


class PEImage:
    def __init__(self, label: str, path: Path) -> None:
        self.label = label
        self.path = path
        self.data = path.read_bytes()
        e_lfanew = struct.unpack_from("<I", self.data, 0x3C)[0]
        self.timestamp = struct.unpack_from("<I", self.data, e_lfanew + 8)[0]
        num_sec = struct.unpack_from("<H", self.data, e_lfanew + 6)[0]
        opt_sz = struct.unpack_from("<H", self.data, e_lfanew + 20)[0]
        self.image_base = struct.unpack_from("<Q", self.data, e_lfanew + 24 + 24)[0]
        self.size_of_image = struct.unpack_from("<I", self.data, e_lfanew + 24 + 56)[0]
        self.pe_key = f"{self.timestamp:08X}_{self.size_of_image:08X}"

        sec_off = e_lfanew + 24 + opt_sz
        self.secs: List[Tuple[str, int, int, int, int]] = []
        for i in range(num_sec):
            o = sec_off + i * 40
            name = self.data[o : o + 8].split(b"\x00", 1)[0].decode("ascii", "ignore")
            vsz, va, rsz, ra = struct.unpack_from("<IIII", self.data, o + 8)
            self.secs.append((name, va, vsz, ra, rsz))

        self.text_va, _, self.text_ra, self.text_rsz = next(
            (va, vsz, ra, rsz) for n, va, vsz, ra, rsz in self.secs if n == ".text"
        )
        self.text = self.data[self.text_ra : self.text_ra + self.text_rsz]

        self.pdata_begins: List[int] = []
        self.pdata_ends: List[int] = []
        for n, va, vsz, ra, rsz in self.secs:
            if n == ".pdata":
                for o in range(ra, ra + rsz, 12):
                    b, e, _ = struct.unpack_from("<III", self.data, o)
                    if b == 0:
                        break
                    self.pdata_begins.append(b)
                    self.pdata_ends.append(e)
                break

    def func_bounds(self, rva: int) -> Tuple[Optional[int], Optional[int]]:
        idx = bisect.bisect_right(self.pdata_begins, rva) - 1
        if idx >= 0 and self.pdata_begins[idx] <= rva < self.pdata_ends[idx]:
            return self.pdata_begins[idx], self.pdata_ends[idx]
        return None, None

    def read_rva(self, rva: int, size: int) -> bytes:
        for _, va, vsz, ra, rsz in self.secs:
            if va <= rva < va + max(vsz, rsz):
                off = ra + (rva - va)
                return self.data[off : off + size]
        return b""

    def scan_pattern(self, pattern: str, max_hits: int = 8) -> List[int]:
        tokens = pattern.strip().split()
        # Find longest contiguous non-wildcard run as fast C-level anchor
        best_start = -1
        best_len = 0
        cur_start = -1
        cur_len = 0
        for idx, tok in enumerate(tokens):
            if tok not in ("?", "??"):
                if cur_start == -1:
                    cur_start = idx
                    cur_len = 1
                else:
                    cur_len += 1
                if cur_len > best_len:
                    best_len = cur_len
                    best_start = cur_start
            else:
                cur_start = -1
                cur_len = 0

        if best_len < 4:
            regex_bytes = b"".join(
                b"." if tok in ("?", "??") else re.escape(bytes([int(tok, 16)]))
                for tok in tokens
            )
            rx = re.compile(regex_bytes, re.DOTALL)
            out: List[int] = []
            for m in rx.finditer(self.text):
                out.append(self.text_va + m.start())
                if len(out) >= max_hits:
                    break
            return out

        anchor = bytes(int(tokens[i], 16) for i in range(best_start, best_start + best_len))
        checks = [(i, int(tok, 16)) for i, tok in enumerate(tokens) if tok not in ("?", "??") and not (best_start <= i < best_start + best_len)]
        pat_len = len(tokens)
        out: List[int] = []
        pos = 0
        text = self.text
        tlen = len(text)
        while True:
            hit = text.find(anchor, pos)
            if hit == -1:
                break
            pos = hit + 1
            start = hit - best_start
            if start < 0 or start + pat_len > tlen:
                continue
            if all(text[start + i] == val for i, val in checks):
                out.append(self.text_va + start)
                if len(out) >= max_hits:
                    break
        return out


def make_masked_aob_at(pe: PEImage, rva: int, length: int = 64) -> Optional[Tuple[str, List[bool]]]:
    """Generate a relocation-masked AOB signature from .text at `rva` of exact `length`."""
    buf = pe.read_rva(rva, length)
    if len(buf) < length:
        return None

    mask = [False] * len(buf)
    i = 0
    while i < len(buf):
        b = buf[i]
        # Mask E8 <rel32> / E9 <rel32>
        if b in (0xE8, 0xE9) and i + 5 <= len(buf):
            for k in range(1, 5):
                mask[i + k] = True
            i += 5
            continue
        # Mask 0F 80..8F <rel32>
        if b == 0x0F and i + 6 <= len(buf) and 0x80 <= buf[i + 1] <= 0x8F:
            for k in range(2, 6):
                mask[i + k] = True
            i += 6
            continue
        # Mask FF 15 / FF 25 <disp32> (IAT call/jmp)
        if b == 0xFF and i + 6 <= len(buf) and buf[i + 1] in (0x15, 0x25):
            for k in range(2, 6):
                mask[i + k] = True
            i += 6
            continue
        # Mask B8 <imm32> (mov eax, stack_frame_size) in prologue
        if b == 0xB8 and i + 5 <= len(buf) and i < 24:
            for k in range(1, 5):
                mask[i + k] = True
            i += 5
            continue
        # Mask [rip+disp32] on REX + op + ModRM(mod=00, rm=101)
        if b in (0x48, 0x4C, 0x44, 0x41) and i + 7 <= len(buf) and buf[i + 1] in (0x8B, 0x8D, 0x89, 0x3B, 0x39, 0x03, 0x2B, 0x85):
            modrm = buf[i + 2]
            if (modrm & 0xC7) == 0x05:
                for k in range(3, 7):
                    mask[i + k] = True
                i += 7
                continue
        i += 1

    # Reject degenerate all-wildcard or too-few-fixed-bytes patterns
    fixed = sum(1 for m in mask if not m)
    if fixed < 16:
        return None
    pat = " ".join("??" if mask[k] else f"{buf[k]:02X}" for k in range(length))
    return pat, mask


def make_body_anchor_aob(
    ref_pe: PEImage,
    tgt_pe: Optional[PEImage],
    begin_rva: int,
) -> Optional[Tuple[str, int, int]]:
    """
    Slide across [begin_rva, end_rva) in ref_pe to find a signature that:
      1) Matches uniquely (1 hit) in ref_pe and resolves via .pdata to begin_rva.
      2) If tgt_pe is provided, matches uniquely (1 hit) in tgt_pe and resolves via .pdata to a valid function start.
    Returns (pattern, ref_hit_offset, tgt_entry_rva) or None.
    """
    fb, fe = ref_pe.func_bounds(begin_rva)
    if fb is None or fe is None:
        fb, fe = begin_rva, begin_rva + 128
    func_len = fe - fb

    # Try offset 0 first, then slide through function body (step 32, capped at 16KB for speed)
    limit = min(func_len - 32, 16384)
    offsets = [0] + list(range(32, max(32, limit), 32))
    for off in offsets:
        scan_rva = fb + off
        for length in (48, 64, 32):
            if off + length > max(func_len, 96):
                continue
            res = make_masked_aob_at(ref_pe, scan_rva, length)
            if not res:
                continue
            pat, _ = res
            ref_hits = ref_pe.scan_pattern(pat, max_hits=2)
            if len(ref_hits) != 1:
                continue
            rb, _ = ref_pe.func_bounds(ref_hits[0])
            if rb != fb:
                continue
            if tgt_pe is not None:
                tgt_hits = tgt_pe.scan_pattern(pat, max_hits=2)
                if len(tgt_hits) != 1:
                    continue
                tb, _ = tgt_pe.func_bounds(tgt_hits[0])
                if tb is None:
                    continue
                return pat, off, tb
            else:
                return pat, off, 0
    return None


def find_ref_anchors_26_60(pe: PEImage) -> Dict[str, Optional[int]]:
    """Locate confirmed anchor RVAs in 1.26.60.5."""
    anchors: Dict[str, Optional[int]] = {
        "LevelRendererPlayer::setupCamera": None,
        "LevelRendererCamera::$render": None,
        "LevelRendererCamera::$preRenderUpdate": None,
        "LocalPlayer::localPlayerTurn": None,
        "MouseDevice::feed": None,
        "RenderChunkBuilder::build": None,
        "Dimension::$onBlockChanged": None,
        "Dimension::getBlockSourceFromMainChunkSource": None,
        "Dimension::getTimeOfDay": None,
        "BlockSource::getBlock": None,
        "BlockSource::getBiome": None,
        "ChunkSource::getExistingChunk": None,
        "Actor::getInterpolatedPosition": None,
    }

    # 1. LevelRendererPlayer::setupCamera: disabled until true 3-arg RVA is resolved
    # (the w26 heuristic matched a 4-arg render function 0xBBE2150/0x4B97030).

    # 2. LevelRendererCamera::$preRenderUpdate: candidate with 0x738, 0x64C, 0x988 (smallest ~5-23KB)
    p738 = struct.pack("<I", 0x738)
    pos = 0
    pre_cands: List[Tuple[int, int]] = []
    while True:
        pos = pe.text.find(p738, pos)
        if pos == -1:
            break
        fb, fe = pe.func_bounds(pe.text_va + pos)
        if fb is not None and fe is not None and fb != anchors["LevelRendererPlayer::setupCamera"]:
            body = pe.text[fb - pe.text_va : fe - pe.text_va]
            if struct.pack("<I", 0x988) in body and struct.pack("<I", 0x64C) in body:
                pre_cands.append((fe - fb, fb))
        pos += 1
    if pre_cands:
        pre_cands.sort()
        anchors["LevelRendererCamera::$preRenderUpdate"] = pre_cands[0][1]

    # 3. BlockSource::getBiome: smallest function with imm64 'getBiome'
    pos = 0
    biome_cands: List[Tuple[int, int]] = []
    while True:
        pos = pe.text.find(b"getBiome", pos)
        if pos == -1:
            break
        fb, fe = pe.func_bounds(pe.text_va + pos)
        if fb is not None and fe is not None:
            biome_cands.append((fe - fb, fb))
        pos += 1
    if biome_cands:
        biome_cands.sort()
        anchors["BlockSource::getBiome"] = biome_cands[0][1]

    # 4. Confirmed 1.26.60.5 RVAs via vtable / xref / disassembly
    anchors["LevelRendererCamera::$render"] = 0x5376690
    anchors["MouseDevice::feed"] = 0x427650
    anchors["RenderChunkBuilder::build"] = 0x7912B10

    return anchors


def verify_struct_offsets_in_body(pe: PEImage, entry_rva: int, expected_imm32: List[Tuple[str, int]]) -> List[Tuple[str, int, bool]]:
    fb, fe = pe.func_bounds(entry_rva)
    if fb is None or fe is None:
        return [(name, val, False) for name, val in expected_imm32]
    body = pe.read_rva(fb, fe - fb)
    results = []
    for name, val in expected_imm32:
        needle = struct.pack("<i", val)
        found = needle in body
        results.append((name, val, found))
    return results


def main() -> int:
    loaded: Dict[str, PEImage] = {}
    for label, path in BINARIES:
        try:
            if not path.exists():
                print(f"[SKIP] {label}: missing at {path}")
                continue
            pe = PEImage(label, path)
            loaded[label] = pe
            print(f"[OK]   {label}: key={pe.pe_key} path={path}")
        except PermissionError as ex:
            print(f"[PERM] {label}: PermissionError ({ex}) — will rely on runtime PatternScanner")
        except OSError as ex:
            print(f"[ERR]  {label}: {ex}")

    if "1.26.60.5" not in loaded:
        print("ERROR: Reference binary 1.26.60.5 not readable.", file=sys.stderr)
        return 1

    ref = loaded["1.26.60.5"]
    tgt = loaded.get("1.26.7003.0") or loaded.get("1.26.65.1")
    anchors = find_ref_anchors_26_60(ref)

    signatures: Dict[str, str] = {}
    for sym, rva in anchors.items():
        if rva is not None:
            res = make_body_anchor_aob(ref, tgt, rva)
            if res:
                pat, off, tgt_entry = res
                signatures[sym] = pat
                print(f"[SIG]  {sym:44s} ref=0x{rva:X} (+0x{off:X}) -> tgt=0x{tgt_entry:X}")
            else:
                print(f"[MISS] {sym:44s} ref=0x{rva:X} (no unique cross-version body anchor)")

    versions_out: Dict[str, dict] = {}
    for label, pe in loaded.items():
        rvas_hex: Dict[str, str] = {}
        print(f"\n=== Signature Verification on {label} ({pe.pe_key}) ===")
        for sym, pat in signatures.items():
            hits = pe.scan_pattern(pat, max_hits=4)
            entry_rva = None
            if len(hits) == 1:
                fb, _ = pe.func_bounds(hits[0])
                entry_rva = fb if fb is not None else hits[0]
                rvas_hex[sym] = f"0x{entry_rva:X}"
            print(f"  {sym:44s} matches={len(hits)} hit={[hex(h) for h in hits]} entry={hex(entry_rva) if entry_rva else None}")

        # Verify key struct offsets in matched functions
        structs_for_ver = VERIFIED_STRUCTS_26_60 if label == "1.26.60.5" else VERIFIED_STRUCTS_26_70
        lrp_st = structs_for_ver["LevelRendererPlayer"]
        lrc_st = structs_for_ver["LevelRendererCamera"]
        verified_structs = True
        if "LevelRendererCamera::$preRenderUpdate" in rvas_hex:
            pre_rva = int(rvas_hex["LevelRendererCamera::$preRenderUpdate"], 16)
            checks = verify_struct_offsets_in_body(pe, pre_rva, [
                ("LevelRendererCamera::mWorldSpaceCamera", lrc_st["mWorldSpaceCamera"]),
            ])
            print(f"  [STRUCT] $preRenderUpdate ({label}): " + ", ".join(f"{n}={v}:{'OK' if ok else 'NO'}" for n, v, ok in checks))
            if not all(ok for _, _, ok in checks):
                verified_structs = False
        else:
            verified_structs = False

        if "LevelRendererCamera::$render" in rvas_hex:
            ren_rva = int(rvas_hex["LevelRendererCamera::$render"], 16)
            checks = verify_struct_offsets_in_body(pe, ren_rva, [
                ("LevelRendererCamera::mDimension", lrc_st["mDimension"]),
                ("ViewRenderData::mIsShadowPass", 135),
            ])
            print(f"  [STRUCT] $render ({label}): " + ", ".join(f"{n}={v}:{'OK' if ok else 'NO'}" for n, v, ok in checks))
            if not all(ok for _, _, ok in checks):
                verified_structs = False
        else:
            verified_structs = False

        versions_out[pe.pe_key] = {
            "fileVersion": label,
            "offsetsVerified": (label == "1.26.60.5") or verified_structs,
            "rvas": rvas_hex,
            "structs": structs_for_ver,
        }

    out_path = Path(r"C:\Users\kaize\Documents\Projects\VibrantPT\build\standalone\offsets.json")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    payload = {
        "signatures": signatures,
        "versions": versions_out,
    }
    out_path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    print(f"\nWrote {out_path} ({out_path.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    if "--verify-actor-prepass" in sys.argv:
        raise SystemExit(verify_actor_prepass_material())
    raise SystemExit(main())
