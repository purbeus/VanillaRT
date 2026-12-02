# VanillaRT Workspace Instructions

Before planning or editing any file in this repository, read:
1. `CONTRACT.md` — Authoritative C++/HLSL/GLSL ABI, D3D12 barriers, universal 16×16 texel-snap visual identity, and visual/frametime gates.
2. `.agents/milestones.md` — Locked M1–M4 roadmap and exit criteria.
3. `.agents/scouting/feature_matrix.md` — Reference shaderpack feature mapping.
4. `.agents/agents/orchestrator.md` and the subagent definitions in `.agents/agents/` (`build-shader-verifier.md`, `visual-verifier.md`, `perf-optimizer.md`, `rt-researcher.md`).

## Non-Negotiable Invariants
- **Contract First:** Never change a struct layout, buffer format, root parameter, or D3D12 barrier without updating `CONTRACT.md` first and mirroring C++, HLSL, and GLSL together.
- **Universal 16×16 Texel-Snap Identity:** Every applicable lighting, shadow, tinted shadow, and water effect must adhere strictly to the 16×16 block texel grid (`CONTRACT.md` §7).
- **Autonomous Verification:** Do not ask the user to visually inspect frames or describe rendering bugs. Test directly inside Minecraft Bedrock Creative world `"test"` using `python tools/verify_capture.py` plus direct inspection of captured PNGs and variance heatmaps.
- **Frametime & Math Gate:** Run `perf-optimizer` on every algorithm change and validate every candidate build against `.agents/perf/baselines.json` with image capture disabled.