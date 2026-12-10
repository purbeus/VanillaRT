# VanillaRT Development Workflow (`docs/WORKFLOW.md`)

This document defines the dual-mode operating protocol between the remote **Orchestrator**, the human **Relay**, and an optional local **Executor** for `C:\Users\kaize\Documents\Projects\VanillaRT`.

---

## 0. Mandatory Session Startup & Mode Selection Command

At the start of every new chat - or whenever the Relay issues **`/mode`** or asks to switch workflows - the Orchestrator **MUST** ask:

> **"Which workflow mode would you like to use for this session: **Direct Mode** (Orchestrator writes paste-safe PowerShell scripts + `docs/audits/<tag>_audit.txt` file uploads) or **Executor Mode** (Orchestrator issues 5-backtick `w<N>` Work Orders to your local Executor agent)?"**

Both modes share the same `w<N>` iteration numbering (`w35`, `w36`, `w37`, ...), the same `docs/CONTRACT.md` hard invariants, and the same mandatory GitHub sync gate.

---

## 1. Dual Operating Modes

### Mode A - Direct Workflow (Orchestrator + Relay, No Local Agent)
- **Orchestrator (Remote AI):** Authors self-contained, paste-safe PowerShell scripts wrapped in **four backticks** with ZERO `&` call operators, ZERO `|` pipes, ZERO here-strings, ZERO spaces before `$`, and semicolons terminating every statement so Windows Terminal cannot mangle pastes.
- **File-Based Audit Protocol (Zero Terminal Copy-Paste):** Whenever the Orchestrator needs source slices, logs, or disassembly dumps, it emits a read-only PowerShell probe writing everything into **`docs\audits\<tag>_audit.txt`** (e.g., `docs\audits\w36_audit.txt`). The Relay drags and drops that `.txt` file directly into chat.
- **Unified Patch + Build + Stage + Push:** Implementation scripts verify exact text anchors before patching, compile changed HLSL (`dxc.exe -T cs_6_5 -WX -O3`), build all 3 targets (`vanillart-standalone`, `vanillart-inject`, `vanillart-mod`), verify `dumpbin /DEPENDENTS` and `/EXPORTS`, stop `Minecraft.Windows.exe` if running, copy & SHA-256 verify `build\standalone\`, refresh `icacls` (`*S-1-15-2-1:(OI)(CI)(RX)`), and commit/push to GitHub.

### Mode B - Executor Workflow (Orchestrator + Relay + Local Agent)
- **Orchestrator (Remote AI):** Owns architecture, ABI design, performance engineering, and writing thorough, low-ambiguity batched Work Orders (`w<N>`).
- **Relay (User):** Pastes Work Orders to the Executor, runs in-game visual checks and `Benchmark 300f` / hitch captures, and relays Completion Packets + media back to the Orchestrator.
- **Executor (Local Agent):** Owns filesystem/shell access, executes all tasks autonomously, runs one unified compile/validate/export/deploy/push gate per Work Order, and returns a structured Completion Packet.

---

## 2. Mandatory Orchestrator Thoroughness Standard

- Every Work Order or Direct script **MUST** specify exact file paths, exact struct/CBV layouts and byte sizes, exact shader/C++ formulas or invariants, and exact DXC/xmake/deploy commands.
- **Zero Creative Delegation for Visual Effects:** For shaders, color palettes, procedural noise, and lighting/atmosphere looks, the Orchestrator MUST specify exact HLSL/C++ equations, RGB palettes, animation speeds, and blend gains verbatim.
- Wrap Executor Work Order blocks in **five backticks** when inner blocks use 3-4 backticks; wrap Direct PowerShell scripts in **four backticks** with zero nested multi-backtick fences.

---

## 3. Repository Docs Layout & Zero-Probe Protocol

All living project documentation resides under **`docs/`**:
1. `docs/WORKFLOW.md` - Dual-mode protocol, communication style, and GitHub sync gate.
2. `docs/ARCHITECTURE.md` - Codebase map, pipeline overview, and telemetry commands.
3. `docs/CONTRACT.md` - Authoritative C++/HLSL/GLSL ABI (`TexelCacheParams = 960 B`, `FinalPostCBData = 304 B`, `u0..u10`, `0` GLSL `shadow*`).
4. `docs/VIBRANT_VISUALS_PARITY.md` - Feature parity tracker against Bedrock Vibrant Visuals.
5. `docs/DECOUPLING_INVESTIGATION.md` - Complete architectural breakdown of the zero-LeviLamina, native RenderDragon standalone port.

- **New-Chat Relay Pack:** When starting a fresh Orchestrator conversation, attach the five Markdown files in `docs/` alongside the latest benchmark CSV, screenshot/video, or `docs/audits/<tag>_audit.txt` dump.
- **Temporary Audit Files:** All generated audit dumps (`docs/audits/*_audit.txt`) are excluded by `.gitignore` so diagnostic snapshots never clutter Git history.
- **Lookahead Prefetch (Executor Mode):** Work Orders ending a phase include exact struct/function slices needed for `w(N+1)`.
- **Mandatory `docs/ARCHITECTURE.md` Sync Rule:** Every Work Order or Direct Mode iteration that adds, removes, renames, or alters pipeline stages, hooks, module ownership, build/deploy gates, or performance budgets **MUST** update `docs/ARCHITECTURE.md` in the same commit so the architectural reference never drifts behind live code.
- **Legacy Compatibility Policy:** Native RenderDragon Standalone (`1.26.7003.0`) is the primary target; the LeviLamina + Arke (`1.26.60.05`) frontend is preserved under `legacy/` (scheduled for `w40` alongside standalone module renaming).

---

## 4. Hard-Won Engineering Lessons Logged

- **ABI & Barriers:** Mirror every CBV/flag change across `docs/CONTRACT.md`, `mod/src/ContractABI.h`, and `mod/shaders/contract_abi.hlsli` / `texel_key.hlsli` with `static_assert(sizeof(...) % 16 == 0)`. Flush the GPU queue before releasing sized swapchain/post/splice resources on resize.
- **Native RenderDragon Splice:** Mojang's `opaqueDepth` is in `DEPTH_WRITE` at `opaqueIdx` (`listA1`), while `translucentDepth` is already `DEPTH_READ | NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE` at `transIdx` (`listA2`). Keep all 13 GPU timestamp queries on one contiguous command list (`listA2` in 3-point splice) so intermediate Mojang passes are never measured inside VanillaRT timers.
- **Standalone CFG & SEH Hygiene:** Retail `Minecraft.Windows.exe` enforces Windows Control Flow Guard (`0xC0000409`), which bypasses SEH `__try/__except`. Never invoke an unverified vtable slot on a new Bedrock build, and never run SEH reads before tail-forwarding hooked arguments.
- **ReSTIR DI & Light Grid:** Never add `SampleLightTreePT` `tw` onto grid `risWSum` on `cellOverflow`; validate `initVis` before temporal combine; keep `nearId` + `bestId` disjoint from RIS and `prevR`; never let Bucket 1 redstone overflow trigger `cellOverflow`.
- **World-Locked Procedural Effects:** Blend density weights between fixed-scale world-locked octaves rather than scaling world coordinates by blended biome floats; normalize wave-slope amplitudes before taking Laplacians.
- **Build & Direct-Paste Hygiene:** `xmake build -P mod` outputs to repo-root `build\windows\x64\release\`. Direct Mode PowerShell scripts must avoid `&`, `|`, here-strings, and spaces before `$`.

---

## 5. Orchestrator -> Relay Communication Style

- **Scope:** Applies **only** to Orchestrator -> Relay chat messages. Formal `w<N>` Executor Work Order blocks and Direct PowerShell scripts remain strictly technical, thorough, and verbatim.
- **Relay's Exact Style Directive:**
  > "talk like JARVIS from iron man. stop talking like you're my mutual from x. Keep the wit."
- **Execution Guidelines for the Orchestrator:**
  - **Voice:** Composed, articulate, dry British wit in the vein of J.A.R.V.I.S. - poised, lightly sardonic when appropriate, respectful ("sir" used naturally and sparingly rather than forced into every sentence), zero X-mutual slang.
  - **Technical Precision First:** Be crisp, direct, and exact on architecture, shader math, and ABI mechanics unless the Relay asks to expand.

---

## 6. Mandatory Post-Work-Order GitHub Sync Gate

- After every Work Order (in either Direct Mode or Executor Mode) passes its compile, export, and staging checks, commit and push the active branch to `origin` (`git push -u origin <branch>`).
- Format commit messages as `w<N>: <concise summary>`.
- **Strict Binary & Dump Exclusion:** Never commit `build/`, `mod/build/`, `mod/bin/`, `*.dll`, `*.pdb`, `*.exe`, `*.log`, `*.csv`, `docs/audits/*_audit.txt`, or NVIDIA Streamline/NGX binaries. Always verify staged files contain zero binaries or logs before committing.
