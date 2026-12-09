# Architectural Investigation: Decoupling VanillaRT from LeviLamina & Arke

**Decision Status (Updated 2026-12-09):**
- **Phase 1 — IMPLEMENTED (Complete on `polish`):**
  1. Added `core/IBedrockWorldAdapter.h` and `core/IGBufferFrontend.h` boundaries isolating the ~80% DXR/SHaRC/ReSTIR/DLSS-RR/Post/Overlay core from LeviLamina & Arke.
  2. Replaced `ll::memory::hook` inside `D3D12ArkeHook.cpp` with vendored **MinHook** (`third_party/minhook/`).
  3. Ported Stage D post-processing (`final.fsh`) into internal HLSL **`mod/shaders/final_post.hlsl`** (`dxr/FinalPostPass.*`); Arke's `final.fsh` is now a 1-tap passthrough.
  4. Added the **in-game `F8` D3D12 Dear ImGui overlay** (`overlay/ImGuiOverlay.*`, `third_party/imgui/`) backed by **`vanillart_settings.json`** (`core/SettingsStore.*`), decoupling all live settings & post-processing from Arke with zero shader reloads.
- **Phase 2 (Standalone Pattern-Scanned / `offsets.json` World Adapter) — ACTIVE / THAWED (2026-12-09 — New Bedrock Game Drop; LeviLamina not yet updated):** Decouples VanillaRT from LeviLamina via `vanillart-standalone.dll` + `vanillart-inject.exe` and `IBedrockWorldAdapter`.
- **Phase 3 (Native RenderDragon / Vibrant Visuals D3D12 Frontend) — ACTIVE / THAWED (2026-12-09 — New Bedrock Game Drop; LeviLamina not yet updated):** Replaces Arke G-buffer heuristics with `RenderDragonFrontend` targeting Mojang's native Vibrant Visuals D3D12 pipeline.
- **Trigger Reminder for Future Sessions:** Whenever a Minecraft Bedrock, Arke, or LeviLamina update breaks VanillaRT, immediately remind the user of **Phase 2** (LeviLamina breakage) and **Phase 3** (Arke breakage) in this document so they can evaluate thawing them.

**Purpose:** Evaluate how deeply VanillaRT currently depends on **LeviLamina** and **Arke**, where breaking changes occur across Minecraft Bedrock / Arke / LeviLamina updates, and what concrete architectures can insulate VanillaRT from those breakages.

---

## 1. Exact Dependency Audit (What VanillaRT Actually Uses Today)

Roughly **~80% of VanillaRT's codebase** (`mod/src/dxr/*`, `mod/src/dlss/*`, `mod/src/camera/*`, `mod/shaders/*.hlsl`) is pure **D3D12 + DXR 1.1 + NVIDIA Streamline** code with **zero** direct references to LeviLamina or Arke APIs. All external coupling is concentrated in two thin boundary layers:

### A. LeviLamina Dependency Surface (`mod/src/VanillaRTMod.cpp` only)
1. **Mod Lifecycle & Allocator Export:** `LL_REGISTER_MOD`, `LL_MEMORY_OPERATORS` (`ll_mod_load`, `ll_memory_operator_overrided`).
2. **Inline Function Hooking:** `ll::memory::hook` / `ll::memory::unhook` (used for **6 Bedrock client functions** + D3D12/DXGI vtable hooks in `D3D12ArkeHook.cpp`):
   - `LevelRendererPlayer::setupCamera` — extracts world camera matrices, `partialTick`, weather/time, and triggers `SyncDynamicEntities`.
   - `LevelRendererCamera::$preRenderUpdate` — reads `BlockSource` / `Dimension` / sky time & weather.
   - `LevelRendererCamera::$render` — ticks `TickFullColumnWorldStreamer`.
   - `RenderChunkBuilder::build` — marks dirty subchunks `(cx, cy, cz)` for voxel BLAS streaming.
   - `RenderChunkGeometry::reset` — evicts unloaded subchunk BLAS slots.
   - `Dimension::$onBlockChanged` — pushes dirty AABBs for instant SHaRC invalidation + subchunk rebuild.
3. **Bedrock Engine Data Structures (`<mc/...>` headers from LeviLamina SDK):**
   - `BlockSource` / `LevelChunk` / `SubChunk` / `Block` / `BlockType` — read-only voxel grid traversal to build DXR BLAS triangles & extract emissive light positions.
   - `Actor` (`getInterpolatedPosition(partialTick)`, `getAABB()`) — dynamic entity shadow boxes and per-entity motion vectors.
   - `Dimension` / `Weather` / `Camera` — sun angle, rain/thunder, view/projection matrices.

**Why LeviLamina breaks:** Every Minecraft Bedrock minor/major patch changes MSVC mangled symbols and struct field offsets (`SubChunk`, `LevelRendererPlayer`, `Block`). VanillaRT cannot compile or load on a new Bedrock version until LeviLamina ships a matching SDK + `SymbolProvider` / `bedrock_runtime_api.lib`, and LeviLamina's own API occasionally changes header layouts or hook macros.

### B. Arke Dependency Surface (`mod/src/hook/D3D12ArkeHook.cpp` + `shaderpack/`)
VanillaRT does **not** link against any Arke library or call any Arke C++ API. Instead, it couples to Arke **implicitly at the D3D12 & filesystem boundary**:
1. **G-Buffer Rasterization (Stage A):** Arke provides the Iris-compatible GLSL pipeline that rasterizes Minecraft's terrain, entities, block entities, sky, particles, and translucent water/glass into `colortex1..4`, `colortex6..7`, and `depthtex0` — including Iris uniforms (`mc_Entity`, `mc_midTexCoord`, `gbufferModelViewInverse`, `sunAngle`, etc.) and `block.properties` material IDs (`10002`, `10030`–`10039`).
2. **D3D12 Render-Target Heuristic Identification (`D3D12ArkeHook.cpp`):** Intercepts `ID3D12Device::CreateCommittedResource` and `ID3D12GraphicsCommandList::OMSetRenderTargets` to recognize Arke's specific 4-RT G-buffer signature `(RGBA8, RGBA8, RGBA16F, RG16F)` + screen-sized `RGBA16F` burst (used to detect shaderpack reloads and find `colortex0..7` & `depthtex0`).
3. **Post-Processing Pass (Stage D):** Arke executes `final.fsh` as a fullscreen pass reading `colortex5` (DLSS-RR output) + G-buffers.
4. **Settings UI & Config File:** Arke renders the in-game shader options menu from `shaders.properties` / `lang/en_US.lang` and persists overrides to `mods/arke/shaderpacks/shaderpack.txt`, which `D3D12ArkeHook.cpp` polls every 45 frames.

**Why Arke breaks:** If Arke changes its internal G-buffer texture formats, render-target bind order, `CreateCommittedResource` allocation sequence, shaderpack directory path, or GLSL uniform semantics (or breaks on a new Bedrock RenderDragon update), VanillaRT's `OMSetRenderTargets` heuristic or `shaderpack/` GLSL can silently mismatch or fail to trigger.

---

## 2. Architectural Options to Protect VanillaRT

### Option 1: Thin ABI Adapter + Standalone Hook/Offset Layer (Decouples from LeviLamina)
Replace direct LeviLamina coupling with a **two-layer split**:
- **`vanillart_core.lib` (100% engine-agnostic):** Contains all DXR 1.1, SHaRC, ReSTIR, Streamline DLSS-RR, and D3D12 hook code. Communicates with Minecraft exclusively through a tiny C++ interface (`IBedrockWorldAdapter`: camera snapshot, block lookup callback, dirty chunk/block notifications, entity positions).
- **Swappable Loader/Hook Backend (2 options sharing the same core):**
  1. **LeviLamina Shim (~250 lines):** Keeps working with LeviLauncher today for users who already run LeviLamina + Arke.
  2. **Standalone Proxy Loader (`dxgi.dll` / `vcruntime` proxy or ModLoader-agnostic DLL):** Uses **SafetyHook / MinHook** instead of `ll::memory::hook` and resolves the 6 function RVAs + ~12 struct field offsets at runtime from a tiny per-version **`offsets.json` + byte-signature scanner** (or Bedrock PDB/BDS symbol map).

- **Protection gained:** Complete immunity to LeviLamina API changes and release delays. Updating for a new Bedrock patch becomes updating ~15 signatures/offsets in a single JSON/header file rather than waiting for a full LeviLamina SDK release.
- **Limitation:** Does not remove Arke by itself; Bedrock still changes internal struct layouts on major updates (though our tiny surface of 6 hooks + `BlockSource`/`SubChunk`/`Actor` changes slowly and can mostly be auto-scanned via patterns).

---

### Option 2: Hook Bedrock's Native RenderDragon / Vibrant Visuals (Deferred Technical Preview) Pipeline (Decouples from Arke)
Minecraft Bedrock's official **Vibrant Visuals / Deferred Technical Preview** (now shipping natively inside RenderDragon on Windows D3D12!) already rasterizes a **native PBR G-buffer** (albedo, world/view normals, metalness/emissive/roughness MER, depth, motion vectors, and translucent passes) directly in D3D12!

How a **RenderDragon-Native** backend would work:
- **G-Buffer Capture:** Intercept RenderDragon's native D3D12 G-buffer render targets (identified by pass order, viewport dimensions, and DXGI formats — or via a lightweight Bedrock PBR resource pack that encodes custom material/bevel channels in MER/normal maps).
- **DXR + DLSS-RR Injection:** Inject VanillaRT's existing Stage A2–C2 compute dispatches + Streamline DLSS-RR right before RenderDragon's deferred lighting/tonemapping pass, overwriting its HDR lighting buffer.
- **Stage D (`final.fsh`) Replacement:** Port `final.fsh` (~450 lines of straightforward GLSL) into a single **HLSL compute/pixel pass (`final_post.hlsl`)** compiled with `dxc.exe` and executed by VanillaRT itself!
- **Settings UI Replacement:** Replace `shaders.properties` / `shaderpack.txt` with a lightweight **in-process D3D12 ImGui overlay** (toggled by a hotkey like `F8`) writing `vanillart_settings.json`.

- **Protection gained:** **100% immune to Arke updates, Arke crashes, Iris GLSL translation quirks, and Arke shader cache corruption.** Also unlocks official Bedrock PBR resource packs (`*.texture_set.json`) and eliminates Arke's OpenGL-to-D3D12 translation overhead (potentially saving another **1–2 ms/frame** and hundreds of MB of VRAM!).
- **Engineering challenges / Trade-offs:**
  1. **No `mc_Entity` / `block.properties` in raw RenderDragon G-buffers:** IntegratedPBR+ and 16×16 texel-coherent generated normals currently rely on `gbuffers_terrain.fsh` having `mc_Entity` and `mc_midTexCoord`. Under RenderDragon, you must either:
     - Ship a companion **Bedrock Vibrant Visuals Resource Pack** (`.texture_set.json` normal/height/MER maps — zero shader code, officially supported by Mojang, survives Bedrock updates!), **or**
     - Infer world-aligned 16×16 texel coordinates and block IDs directly inside our HLSL compute shader by querying our **already-existing DXR voxel/subchunk metadata (`ChunkGeometryPool`)** at each G-buffer `worldPos`! *(Note: VanillaRT ALREADY streams every subchunk's block IDs and material IDs to the GPU!)*
  2. **RenderDragon pass-signature maintenance:** Mojang occasionally tweaks RenderDragon's internal pass order or G-buffer formats on major engine updates, requiring an occasional D3D12 capture (RenderDoc / PIX) to refresh resource detection rules — though far less volatile than third-party mod internals.
  3. **Custom UI work:** Requires maintaining an ImGui D3D12 overlay (~400–600 lines) instead of relying on Arke's menu.

---

### Option 3: Hybrid "Stability Shield" Architecture (Recommended)
Combine the lowest-risk parts of Option 1 and Option 2 into a **clean, incremental 3-phase architecture** where you never break the working mod while progressively eliminating external risk:

1. **Core Isolation (Zero external deps in 80% of repo):**
   - Extract `IBedrockWorldAdapter` (world/chunk/entity/camera bridge) and `IGBufferFrontend` (G-buffer resource handles + post-pass hook + settings source).
   - Port `final.fsh` into an internal HLSL compute shader (`final_post.hlsl`) so VanillaRT controls post-processing directly regardless of frontend.
   - Add an optional lightweight **D3D12 ImGui settings overlay** (`F8`) backed by `vanillart_settings.json` (can still mirror `shaderpack.txt` when running under Arke).
2. **Backend A (Today's fast path):** Keep the thin **LeviLamina + Arke** adapter working seamlessly for existing LeviLauncher users.
3. **Backend B (Future-proof fallback):** Add a **Standalone Pattern-Scanned World Adapter** (eliminating hard reliance on LeviLamina SDK releases) and a **Vibrant Visuals / RenderDragon D3D12 Frontend** (eliminating hard reliance on Arke).

Because VanillaRT **already owns its own voxel world representation, BLAS/TLAS builder, emissive light tree, SHaRC cache, path tracer, translucent composite, and DLSS-RR pipeline**, switching frontends only changes *where the 4 G-buffer textures come from* — the entire lighting engine remains untouched.

---

### Option 4: Fork / Bundle a Pinned Arke Subset
Forking Arke (or compiling a minimal custom Iris-to-D3D12 shim) freezes Arke's behavior, **but** you inherit the entire maintenance burden of keeping an Iris GLSL translator & RenderDragon mesh-interception layer alive across every Mojang update. **Not recommended** unless Arke is open-source, small, and actively co-maintained.

---

## 3. Evaluation Matrix

| Criterion | Current (LL + Arke) | Option 1: Standalone World Adapter + Arke | Option 2: Standalone + RenderDragon / Vibrant Visuals | Option 3: Hybrid Stability Shield (Phased) |
| --- | :---: | :---: | :---: | :---: |
| **Immune to LeviLamina breaking updates** | No | **Yes** | **Yes** | **Yes (Phase 2)** |
| **Immune to Arke breaking updates** | No | No | **Yes** | **Yes (Phase 3)** |
| **Effort to update on new Bedrock patch** | Blocked on LL + Arke | Blocked on Arke only | Update ~15 offsets/RT sigs (1–2 days) | Flexible (use whichever is ready first) |
| **Visual Parity (16×16 bevels, IPBR+)** | 100% | 100% | 95–100% (via VV pack or DXR voxel lookup) | **100%** |
| **Performance & VRAM Overhead** | Baseline | Baseline | **Best** (removes Arke GLSL layer: ~1–2 ms & 200+ MB saved) | **Best once Phase 3 lands** |
| **Initial Implementation Effort** | Done | Low–Medium (~1–2 weeks) | High (~4–6 weeks) | Incremental (ships value at every phase) |
| **Risk to Current `polish` Stability** | None | Low | High if done all-at-once | **Very Low** |

---

## 4. Recommended Next Steps (For Your Evaluation)

1. **Immediate (Low Effort, High Value — Phase 1):**
   - Introduce `IBedrockWorldAdapter` and `IGBufferFrontend` boundaries so `mod/src/dxr/*` and `mod/src/dlss/*` stay 100% decoupled.
   - Replace `ll::memory::hook` inside `D3D12ArkeHook.cpp` with **SafetyHook/MinHook** (already zero Bedrock symbols needed for D3D12/DXGI!).
   - Decide whether you want an **in-game ImGui overlay (`F8`)** + HLSL `final_post.hlsl` so VanillaRT stops depending on Arke for post-processing and settings UI.
2. **Short-Term (Decouple from LeviLamina — Phase 2):**
   - Build a tiny **pattern-scanner + `offsets.json`** backend for the 6 Bedrock hooks + `BlockSource`/`SubChunk`/`Actor` reads. Even if you keep LeviLauncher as a convenient loader, VanillaRT will no longer break on LeviLamina API refactors or wait on SDK bumps.
3. **Medium-Term (Decouple from Arke — Phase 3):**
   - Take a single **RenderDoc / PIX D3D12 frame capture** of Minecraft Bedrock with **Vibrant Visuals** enabled to inspect Mojang's native G-buffer formats (Albedo, Normal, MER, Depth, Motion Vectors).
   - If the native G-buffer passes are clean and stable across two consecutive Bedrock patches, implement the `RenderDragonFrontend` + companion Vibrant Visuals texture-set pack (or GPU voxel-ID normal/PBR lookup) — eliminating Arke entirely and reclaiming both Arke's raster overhead and VRAM!
