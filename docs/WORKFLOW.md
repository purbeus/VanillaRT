# VibrantPT Development Workflow (`docs/WORKFLOW.md`)

Defines the operating protocol between the remote **Orchestrator**, the human **Relay**, and the local **Executor** (Antigravity / Neon Low) for `C:\Users\kaize\Documents\Projects\VanillaRT` on branch `feat/renderdragon-native`.

---

## 1. Active Operating Mode: Executor Mode (Antigravity)
- **Orchestrator (Remote AI):** Owns architecture, ABI contracts, shader/C++ design, performance analysis, and authoring thorough, low-ambiguity batched Work Orders (`w<N>`).
- **Executor (Local Agent in Antigravity):** Has direct read/write filesystem and shell access. Reads exact source files before editing, executes all Work Order tasks autonomously, runs the unified verify/build/stage/push gate, and returns a structured **Completion Packet** plus lookahead prefetches.
- **Relay (User):** Pastes Work Orders to the Executor, verifies builds in-game via Desktop `Launch VibrantPT.lnk` (or `VibrantPT-Launcher.exe` once built), and shares screenshots, logs, and Completion Packets back to the Orchestrator.
- **Direct Mode Fallback:** When no local agent is active, use read-only `docs\audits\<tag>_audit.txt` probes and single-block paste-safe PowerShell scripts.

---

## 2. Living Documentation Set
1. `docs/WORKFLOW.md` - Operating protocol, build/verify gates, and anti-drift rules.
2. `docs/ARCHITECTURE.md` - Standalone RenderDragon 1.26.7003.0 pipeline, split modules, threading model, and VibrantPT Core vs. drop-in Style Pack boundary.
3. `docs/CONTRACT.md` - Authoritative C++/HLSL ABI, cbuffer byte sizes, D3D12 resource states, and telemetry schema.
4. `docs/MASTER_EXECUTION_PLAN_W58_TO_1_0.md` - Locked architectural decisions (Blocks 1-4) and wave sequence (`w58a` -> `w63` Release 1.0).
5. `.agents/milestones.md` - Completed milestones and active wave checklist.

---

## 3. Non-Negotiable Technical Invariants
- **Zero Unseen Edits:** Always read target files in full (or exact line ranges) before patching. Never guess Bedrock `1.26.7003.0` offsets or vtable slots (invalid vtable calls trigger Windows CFG `0xC0000409` past SEH).
- **Contract-First ABI Symmetry:** Mirror every CBV/struct/flag change across `docs/CONTRACT.md`, `mod/src/ContractABI.h`, and `mod/shaders/*.hlsli`, verified by `python tools/check_abi.py`.
- **Product Boundary:** **VibrantPT** is the pure physically based DXR 1.1 path-tracing engine. **DitherTracer** is a separate built-in **drop-in Style Pack** (`packs/dithertracer/`), establishing the public pack ecosystem.
- **NVMe Log Isolation:** All runtime logs (`vanillart_standalone.log`, `vanillart_crash.log`, `vanillart_calibration.log`, `vanillart_hitch.log`, `vanillart_bench.csv`, `vanillart_rd_dump.log`) write to `build\standalone\logs\` on C: NVMe. Keep VEH `vanillart_crash.log` strictly synchronous.
- **HLSL cs_6_5 Rules:** Compile with `-T cs_6_5 -WX -O3 -I mod/shaders` into gitignored `build/generated/dxil/`. Never hold two live `RayQuery` objects simultaneously; keep `WaveActiveAllTrue` sky early-out intact.

---

## 4. Mandatory Build, Verify, Stage & GitHub Sync Gate
1. **ABI Guard:** Run `python tools/check_abi.py` (exit code 0).
2. **Build Standalone Targets:** Run `xmake build -P mod -v vanillart-standalone vanillart-inject` (outputs to repo-root `build\windows\x64\release\`). Legacy `vanillart-mod` is gated behind `xmake f -P mod --with-legacy=y` and only built when explicitly requested for pre-release comparisons.
3. **Dependency Check:** Run `dumpbin /DEPENDENTS build\windows\x64\release\vanillart-standalone.dll` and confirm **ZERO** `LeviLamina.dll` or `bedrock_runtime_api.dll` imports.
4. **Stage & ACLs:** Stop `Minecraft.Windows.exe` and `vanillart-inject.exe` if running; copy `vanillart-standalone.dll`, `vanillart-standalone.pdb`, and `vanillart-inject.exe` to `build\standalone\`; verify SHA-256 parity; grant AppContainer ACLs:
   - `icacls build\standalone /grant "*S-1-15-2-1:(OI)(CI)(RX)" /T`
   - `icacls build\standalone\logs /grant "*S-1-15-2-1:(OI)(CI)(M)" /T`
5. **GitHub Sync:** Stage source/doc changes only (exclude `docs/audits/`, `build/`, `*.dll`, `*.pdb`, `*.exe`, `*.log`, `*.csv`, `*.lnk`, and generated `*DXIL.h`), commit as `w<N>: <concise summary>`, and push `git push -u origin feat/renderdragon-native`.
