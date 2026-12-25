#!/usr/bin/env python3
"""
VibrantPT Automated C++/HLSL ABI Guard (tools/check_abi.py)
Standard-library Python 3 only. Invoked in mod/xmake.lua before_build.
"""

import ast
import operator
import os
import re
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

CPP_ABI_PATH = REPO_ROOT / "mod" / "src" / "ContractABI.h"
CPP_FINAL_POST_PATH = REPO_ROOT / "mod" / "src" / "dxr" / "FinalPostPass.cpp"
HLSL_ABI_PATH = REPO_ROOT / "mod" / "shaders" / "contract_abi.hlsli"
HLSL_TEXEL_KEY_PATH = REPO_ROOT / "mod" / "shaders" / "texel_key.hlsli"
HLSL_FINAL_POST_PATH = REPO_ROOT / "mod" / "shaders" / "final_post.hlsl"

_BIN_OPS = {
    ast.Add: operator.add,
    ast.Sub: operator.sub,
    ast.Mult: operator.mul,
    ast.FloorDiv: operator.floordiv,
    ast.Div: operator.floordiv,
    ast.LShift: operator.lshift,
    ast.RShift: operator.rshift,
    ast.BitOr: operator.or_,
    ast.BitAnd: operator.and_,
    ast.BitXor: operator.xor,
}
_UNARY_OPS = {
    ast.UAdd: operator.pos,
    ast.USub: operator.neg,
    ast.Invert: operator.invert,
}


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return text


def _eval_ast_node(node: ast.AST) -> int:
    if isinstance(node, ast.Expression):
        return _eval_ast_node(node.body)
    if isinstance(node, ast.Constant) and isinstance(node.value, int) and not isinstance(node.value, bool):
        return int(node.value)
    if isinstance(node, ast.UnaryOp) and type(node.op) in _UNARY_OPS:
        return int(_UNARY_OPS[type(node.op)](_eval_ast_node(node.operand)))
    if isinstance(node, ast.BinOp) and type(node.op) in _BIN_OPS:
        return int(_BIN_OPS[type(node.op)](_eval_ast_node(node.left), _eval_ast_node(node.right)))
    raise ValueError(f"Unsupported AST node in constant expression: {type(node).__name__}")


def eval_int_expr(expr: str) -> int:
    s = expr.strip()
    s = re.sub(r"([0-9a-fA-FxX]+)[uUlL]+\b", r"\1", s)
    if not re.fullmatch(r"[0-9a-fA-FxX\s\<\>\|\&\^\+\-\*\/\(\)~]+", s):
        raise ValueError(f"Unsupported constant expression: {expr!r}")
    tree = ast.parse(s, mode="eval")
    return _eval_ast_node(tree)


def camel_to_upper_snake(name: str) -> str:
    # Handle acronyms/numbers like D3D12, ReSTIR, GI
    s = name
    if s.startswith("k"):
        s = s[1:]
    s = s.replace("ReSTIR", "Restir").replace("D3D12", "D3d12_").replace("GI", "Gi")
    s = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", s)
    s = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", s)
    s = re.sub(r"__+", "_", s).strip("_")
    return s.upper()


def parse_cpp_constants(path: Path) -> dict[str, int]:
    text = strip_comments(path.read_text(encoding="utf-8"))
    out: dict[str, int] = {}
    pat = re.compile(
        r"(?:inline\s+)?constexpr\s+uint32_t\s+(k(?:MatFlag|RayMask|FeatureFlag|TexelCacheFlag|FinalPostFlag)\w*)\s*=\s*([^;]+);"
    )
    for m in pat.finditer(text):
        name, expr = m.group(1), m.group(2)
        out[name] = eval_int_expr(expr)
    return out


def parse_hlsl_constants(paths: list[Path]) -> dict[str, int]:
    out: dict[str, int] = {}
    pat = re.compile(
        r"static\s+const\s+uint\s+((?:MAT_FLAG_|RAY_MASK_|FEATURE_FLAG_|TEXEL_CACHE_FLAG_|FINAL_POST_FLAG_|POST_FLAG_)\w+)\s*=\s*([^;]+);"
    )
    for p in paths:
        text = strip_comments(p.read_text(encoding="utf-8"))
        for m in pat.finditer(text):
            name, expr = m.group(1), m.group(2)
            out[name] = eval_int_expr(expr)
    return out


def parse_cpp_static_assert_size(path: Path, struct_name: str) -> int | None:
    text = strip_comments(path.read_text(encoding="utf-8"))
    pat = re.compile(
        rf"static_assert\s*\(\s*sizeof\s*\(\s*{re.escape(struct_name)}\s*\)\s*==\s*(\d+)[uUlL]*\s*,"
    )
    m = pat.search(text)
    return int(m.group(1)) if m else None


HLSL_TYPE_BYTES = {
    "float": 4,
    "uint": 4,
    "int": 4,
    "float2": 8,
    "uint2": 8,
    "int2": 8,
    "float3": 12,
    "uint3": 12,
    "int3": 12,
    "float4": 16,
    "uint4": 16,
    "int4": 16,
    "float4x4": 64,
}


def compute_hlsl_block_size(path: Path, kind: str, block_name: str) -> tuple[int, int]:
    """
    Returns (byte_size, field_count) for an HLSL cbuffer or struct.
    Follows HLSL cbuffer packing (16-byte register boundary for cbuffers,
    4-byte packing for StructuredBuffer structs).
    """
    text = strip_comments(path.read_text(encoding="utf-8"))
    if kind == "cbuffer":
        pat = re.compile(
            rf"cbuffer\s+{re.escape(block_name)}\s*(?::\s*register\([^)]*\))?\s*\{{(.*?)\}};",
            flags=re.S,
        )
    else:
        pat = re.compile(
            rf"struct\s+{re.escape(block_name)}\s*\{{(.*?)\}};",
            flags=re.S,
        )
    m = pat.search(text)
    if not m:
        raise RuntimeError(f"Could not find HLSL {kind} {block_name} in {path}")
    body = m.group(1)

    offset = 0
    fields = 0
    for raw_stmt in body.split(";"):
        stmt = raw_stmt.strip()
        if not stmt:
            continue
        stmt = re.sub(r"\b(?:row_major|column_major)\s+", "", stmt)
        fm = re.match(r"(\w+)\s+(\w+)(?:\[(\d+)\])?$", stmt)
        if not fm:
            raise RuntimeError(f"Unparsed HLSL field in {block_name}: {stmt!r}")
        ty, _fname, arr = fm.group(1), fm.group(2), fm.group(3)
        if ty not in HLSL_TYPE_BYTES:
            raise RuntimeError(f"Unknown HLSL type {ty!r} in {block_name}")
        elem_sz = HLSL_TYPE_BYTES[ty]
        fields += 1
        if arr is not None:
            count = int(arr)
            if kind == "cbuffer":
                # Arrays in cbuffers start on 16-byte boundary; each element is padded to 16 bytes
                if offset % 16 != 0:
                    offset = (offset + 15) & ~15
                stride = (elem_sz + 15) & ~15
                offset += (count - 1) * stride + elem_sz
            else:
                offset += count * elem_sz
        else:
            if kind == "cbuffer":
                if elem_sz >= 16:
                    if offset % 16 != 0:
                        offset = (offset + 15) & ~15
                    offset += elem_sz
                else:
                    # Cannot cross a 16-byte boundary
                    if (offset % 16) + elem_sz > 16:
                        offset = (offset + 15) & ~15
                    offset += elem_sz
            else:
                offset += elem_sz

    if kind == "cbuffer" and offset % 16 != 0:
        offset = (offset + 15) & ~15
    return offset, fields


def main() -> int:
    errors: list[str] = []

    # 1. Verify shared bitflags
    cpp_flags = parse_cpp_constants(CPP_ABI_PATH)
    hlsl_flags = parse_hlsl_constants([HLSL_ABI_PATH, HLSL_TEXEL_KEY_PATH, HLSL_FINAL_POST_PATH])

    verified_flags = 0
    for cpp_name, cpp_val in sorted(cpp_flags.items()):
        hlsl_name = camel_to_upper_snake(cpp_name)
        # Special alias for kFinalPostFlagD3D12YDown -> POST_FLAG_D3D12_Y_DOWN
        if hlsl_name not in hlsl_flags and hlsl_name.startswith("FINAL_POST_FLAG_"):
            alt = hlsl_name.replace("FINAL_POST_FLAG_", "POST_FLAG_", 1)
            if alt in hlsl_flags:
                hlsl_name = alt
        if hlsl_name not in hlsl_flags:
            errors.append(f"Missing HLSL flag for C++ {cpp_name} (expected {hlsl_name})")
        else:
            hlsl_val = hlsl_flags[hlsl_name]
            if cpp_val != hlsl_val:
                errors.append(
                    f"Flag mismatch: C++ {cpp_name}=0x{cpp_val:X} vs HLSL {hlsl_name}=0x{hlsl_val:X}"
                )
            else:
                verified_flags += 1

    # 2. Verify shared structs / cbuffers
    struct_checks = [
        ("FrameConstants", CPP_ABI_PATH, "cbuffer", "FrameConstantsCB", HLSL_ABI_PATH),
        ("TexelCacheParams", CPP_ABI_PATH, "cbuffer", "TexelCacheParamsCB", HLSL_TEXEL_KEY_PATH),
        ("FinalPostCBData", CPP_FINAL_POST_PATH, "cbuffer", "FinalPostCB", HLSL_FINAL_POST_PATH),
        ("EmissiveLight", CPP_ABI_PATH, "struct", "EmissiveLight", HLSL_ABI_PATH),
        ("InstanceMetadata", CPP_ABI_PATH, "struct", "InstanceMetadata", HLSL_ABI_PATH),
    ]

    summary_parts: list[str] = []
    for cpp_struct, cpp_path, hlsl_kind, hlsl_name, hlsl_path in struct_checks:
        cpp_sz = parse_cpp_static_assert_size(cpp_path, cpp_struct)
        if cpp_sz is None:
            errors.append(f"Missing static_assert(sizeof({cpp_struct}) == ...) in {cpp_path.name}")
            continue
        try:
            hlsl_sz, hlsl_fields = compute_hlsl_block_size(hlsl_path, hlsl_kind, hlsl_name)
        except Exception as exc:
            errors.append(str(exc))
            continue

        if cpp_sz % 16 != 0:
            errors.append(f"C++ {cpp_struct} size {cpp_sz} is not 16-byte aligned")
        if hlsl_sz % 16 != 0:
            errors.append(f"HLSL {hlsl_name} size {hlsl_sz} is not 16-byte aligned")
        if cpp_sz != hlsl_sz:
            errors.append(
                f"Struct size mismatch: C++ {cpp_struct}={cpp_sz} B vs HLSL {hlsl_name}={hlsl_sz} B"
            )
        else:
            summary_parts.append(f"{cpp_struct}={cpp_sz}B({hlsl_fields}f)")

    if errors:
        print("[ABI FAIL] C++/HLSL ABI mismatches detected:", file=sys.stderr)
        for e in errors:
            print(f"  - {e}", file=sys.stderr)
        return 1

    print(
        f"[ABI OK] Verified {verified_flags} bitflags and {len(summary_parts)} structs: "
        + ", ".join(summary_parts)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
