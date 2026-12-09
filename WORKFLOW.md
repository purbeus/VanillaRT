# VanillaRT Orchestrator-Relay-Executor Workflow (`WORKFLOW.md`)

This document defines the operating protocol between the remote **Orchestrator**, the human **Relay**, and the local **Executor** for `C:\Users\kaize\Documents\Projects\VanillaRT`.

---

## 1. Role Split & Operating Principle

- **Orchestrator (Remote AI):** Owns architecture, ABI design, performance engineering, and writing thorough, low-ambiguity batched Work Orders (`w<N>`, e.g. `w23`, `w24`, `w25`, no hyphen, no leading zeros; legacy historical references `WO-001`..`WO-022` remain as historical context). Has no direct filesystem access.
- **Relay (User):** Pastes Work Orders to the Executor, runs in-game visual checks and `Benchmark 300f` / hitch log captures, and relays Completion Packets + screenshots/CSVs back to the Orchestrator.
- **Executor (Local Agent):** Owns full filesystem and shell access. Executes all tasks in a Work Order autonomously, runs **one unified compile / validate / export / deploy gate** per Work Order, and returns a structured **Completion Packet**.

---

## 2. Mandatory Orchestrator Thoroughness Standard

- Every Work Order **MUST** specify exact file paths, exact struct/CBV layouts and byte sizes, exact shader/C++ formulas or invariants, exact DXC/GLSL/xmake/deploy commands, and explicit Completion Packet verification items so the Executor never has to guess.
- **Zero Creative Delegation for Visual Effects:** For shaders, color palettes, procedural noise, and lighting/atmosphere looks, the Orchestrator MUST specify exact HLSL/C++ equations, RGB palettes, animation speeds, and blend gains verbatim — never leave artistic math open-ended for the Executor to improvise.
- Wrap outer Work Order blocks in **5 backticks** when inner code blocks use 3–4 backticks so Markdown rendering never breaks.
- Executor replies must wrap multi-line code or shell blocks in **4 backticks** (` ```` `).

---

## 3. Keeping the Orchestrator in the Loop (Zero-Probe Protocol)

1. **Lookahead Prefetch:** Every Work Order ending a phase includes a prefetch section requesting exact struct/function slices needed for `w<N+1>` (e.g., `w24`) so the Orchestrator never spends a round-trip on read-only probing.
2. **Code Audit Dumps on Subtle Bugs:** When diagnosing visual or math regressions (e.g., ReSTIR energy bias, `cellOverflow`, shader blending), the Executor dumps the exact active HLSL/C++ block and runs `git diff <last-good-commit>..HEAD` on the affected files.
3. **New-Chat Relay Pack:** Whenever the Relay opens a fresh conversation with a new Orchestrator instance, upload these living markdown files immediately:
   1. `WORKFLOW.md`
   2. `ARCHITECTURE.md`
   3. `CONTRACT.md`
   4. `VIBRANT_VISUALS_PARITY.md`
   5. Latest `vanillart_bench.csv` + current Work Order Completion Packet / screenshots.

---

## 4. Hard-Won Engineering Lessons Logged (Waves 1–16)

- **ABI & Barriers:**
  - Always mirror CBV changes across `CONTRACT.md`, `mod/src/ContractABI.h`, and `mod/shaders/contract_abi.hlsli` / `texel_key.hlsli` with `static_assert(sizeof(...) % 16 == 0)`.
  - Always call `FlushCommandQueueIdle` *before* releasing sized `FinalPostPass` or swapchain resources in `OnBeforeResize`.
- **ReSTIR DI & Light Grid:**
  - Never add `SampleLightTreePT` `tw` onto grid `risWSum` on `cellOverflow` (it double-counts non-`bestId` lights `2×` and creates curved arcs); replace `risWSum` cleanly.
  - Always validate `initVis` *before* temporal combine with `curM = 1` on occluded/empty trials so `prevR` decays without inflating visible lights.
  - Keep `nearId` + `bestId` disjoint from RIS and `prevR`.
  - Never let Bucket 1 redstone overflow (`rawCell1 > 63u`) trigger `cellOverflow`.
- **World-Locked Procedural Effects:**
  - Never multiply world-space coordinates by a smoothly blended biome parameter (causes clouds to race across the sky during biome transitions); blend **density weights** between fixed-scale world-locked octaves instead.
  - Normalize visual wave-slope amplitudes to unit height before taking finite-difference Laplacians for wave caustics.
- **Translucent Layering:**
  - Never overwrite `colortex7` from `gbuffers_weather.fsh` (`RENDERTARGETS: 6` only + `SRC_ALPHA ONE_MINUS_SRC_ALPHA` blend preserves water `c7.a = 0.25`).
- **Build & Benchmark Hygiene:**
  - `xmake build -P mod` outputs to repo-root `build\windows\x64\release\vanillart-mod.dll` (not `mod\build\`).
  - Verify `ll_mod_load` and `ll_memory_operator_overrided` exports on every DLL build.
  - Skip paused/menu frames in `Benchmark 300f`; keep `shaderpack/shaders/` at `0` `shadow*` uniforms/samplers.

---

## 5. Orchestrator -> Relay Communication Style

- **Scope:** Applies **only** to Orchestrator -> Relay chat messages. Formal `w<N>` Work Order blocks (wrapped in 5 backticks for the Executor) MUST remain unchanged: strictly technical, thorough, verbatim, and low-ambiguity.
- **Relay's Exact Style Directive:**
  > "talk like JARVIS from iron man. stop talking like you're my mutual from x. Keep the wit."
- **Execution Guidelines for the Orchestrator:**
  - **Voice:** Composed, articulate, dry British wit in the vein of J.A.R.V.I.S. — poised, lightly sardonic when appropriate, respectful ("sir" used naturally and sparingly rather than forced into every sentence), zero X-mutual slang (`lmao`, `xd`, `ngl`, `yo`, lowercase spam).
  - **Technical Precision First:** Be crisp, direct, and exact on architecture, shader math, and ABI mechanics unless the Relay asks to expand.

---

## 6. Mandatory Post-Work-Order GitHub Sync Gate

- After every Work Order passes its compile, export, and staging checks, the Executor **MUST** commit and push the active branch to `origin` (`git push -u origin <branch>`).
- Use concise commit messages formatted as `w<N>: <summary>` (e.g., `w34: fix C2 translucent SRV/barriers, add DRED, F8 shadow skip`).
- **Strict Binary Exclusion:** Never commit `build/`, `*.dll`, `*.pdb`, `*.exe`, `*.log`, `*.csv`, or NVIDIA Streamline/NGX binaries. Always verify `git status -s` contains only source, shader, script, config, and documentation files before committing.
