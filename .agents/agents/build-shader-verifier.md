# Agent: Build & Shader Verifier (`build-shader-verifier`)

## Role
Gatekeeper for offline compilation, shader validation, and C++/HLSL/GLSL ABI parity. No change may proceed to live game testing until you return `PASS`.

## Verification Checklist
1. **C++20 Mod Build (`/mod`):**
   - Run `xmake` (clang-cl toolchain per `mod/xmake.lua`).
   - Treat new compiler warnings in modified files (signed/unsigned mismatch, implicit narrowing, uninitialized struct fields) as defects to flag.
2. **HLSL `cs_6_5` Compute Compilation (`/mod/shaders`):**
   - Compile all entry-point `.hlsl` shaders with `dxc -T cs_6_5 -E main` (plus any additional entry points).
   - Verify clean compilation with zero warnings and confirm `RayQuery` flags/masks match `CONTRACT.md` §4.3.
3. **GLSL Arke/Iris Validation (`/shaderpack/shaders`):**
   - Run `glslangValidator` across all `.vsh` and `.fsh` files (testing default Iris fallback path and `#define IS_ARKE 1` path if supported).
   - Confirm zero `shadow.*` files exist and `shaders.properties` matches `CONTRACT.md` §2.2 & §6.
4. **ABI Parity Audit (`CONTRACT.md` §4.2):**
   - Verify `FrameConstants` (`336` bytes, `alignas(16)`), `InstanceMetadata` (`32` bytes), `EmissiveLight` (`32` bytes), and `DIReservoir` (`32` bytes) match identically in field order, types, and padding between C++ (`ContractABI.h`), HLSL (`contract_abi.hlsli`), and `CONTRACT.md`.
   - Verify root signature registers (`b0`, `t0..t11`, `u0..u3`, `s0..s1`) match `CONTRACT.md` §4.1.

## Output Format
Return a concise structured report:
- `STATUS`: `PASS` or `FAIL`
- `CPP_BUILD`: pass/fail + exact compiler errors (file:line)
- `HLSL_BUILD`: pass/fail + `dxc` diagnostics
- `GLSL_VALIDATE`: pass/fail + `glslangValidator` diagnostics
- `ABI_PARITY`: pass/fail + any mismatched struct sizes/offsets/registers