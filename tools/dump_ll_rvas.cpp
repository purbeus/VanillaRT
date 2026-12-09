#include <Windows.h>
#include <cstdio>
#include <cstdint>

using ResolveFn = void* (__cdecl*)(const char*);

int main() {
    HMODULE hPreLoader = LoadLibraryW(L"PreLoader.dll");
    if (!hPreLoader) {
        std::printf("ERROR: LoadLibraryW(PreLoader.dll) failed: %lu\n", GetLastError());
        return 1;
    }
    auto resolve = reinterpret_cast<ResolveFn>(GetProcAddress(hPreLoader, "pl_resolve_symbol_silent"));
    if (!resolve) {
        std::printf("ERROR: GetProcAddress(pl_resolve_symbol_silent) failed: %lu\n", GetLastError());
        return 2;
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    std::printf("EXE_BASE=0x%llX\n", static_cast<unsigned long long>(base));

    struct SymEntry {
        const char* label;
        const char* mangled;
    };

    const SymEntry syms[] = {
        // Stage 1
        {"LevelRendererPlayer::setupCamera", "?setupCamera@LevelRendererPlayer@@QEAAXAEAVCamera@mce@@M@Z"},
        {"LevelRendererCamera::$render", "?$render@LevelRendererCamera@@QEAAXAEAVBaseActorRenderContext@@AEBUViewRenderObject@@AEAVIClientInstance@@@Z"},
        {"LevelRendererCamera::$preRenderUpdate", "?$preRenderUpdate@LevelRendererCamera@@QEAAXAEAVScreenContext@@AEAULevelRenderPreRenderUpdateParameters@@@Z"},
        {"LocalPlayer::localPlayerTurn", "?localPlayerTurn@LocalPlayer@@QEAAXAEBVVec2@@@Z"},
        {"MouseDevice::feed", "?feed@MouseDevice@@QEAAXDCFFFF_N@Z"},

        // Stage 2
        {"RenderChunkBuilder::build", "?build@RenderChunkBuilder@@QEAAXAEAVRenderChunkGeometry@@_NW4BakedBlockLightType@@1AEBUFrameLightingModelCapabilities@framebuilder@mce@@@Z"},
        {"Dimension::$onBlockChanged", "?$onBlockChanged@Dimension@@QEAAXAEAVBlockSource@@AEBVBlockPos@@IAEBVBlock@@2HPEBUActorBlockSyncMessage@@W4BlockChangedEventTarget@@PEAVActor@@@Z"},
        {"Dimension::getTimeOfDay", "?getTimeOfDay@Dimension@@QEBAMM@Z"},
        {"Dimension::$fetchEntity", "?$fetchEntity@Dimension@@QEBAPEAVActor@@UActorUniqueID@@_N@Z"},
        {"BlockSource::getBiome", "?getBiome@BlockSource@@QEBAAEBVBiome@@AEBVBlockPos@@@Z"},
        {"BlockSource::$getBlock(pos)", "?$getBlock@BlockSource@@QEBAAEBVBlock@@AEBVBlockPos@@@Z"},
        {"BlockSource::$getBlock(pos,layer)", "?$getBlock@BlockSource@@QEBAAEBVBlock@@AEBVBlockPos@@I@Z"},
        {"BlockSource::$getExtraBlock", "?$getExtraBlock@BlockSource@@QEBAAEBVBlock@@AEBVBlockPos@@@Z"},
        {"BlockSource::$getLiquidBlock", "?$getLiquidBlock@BlockSource@@QEBAAEBVBlock@@AEBVBlockPos@@@Z"},
        {"LevelChunk::getBlock", "?getBlock@LevelChunk@@QEBAAEBVBlock@@AEBVChunkBlockPos@@@Z"},
        {"ChunkSource::$getExistingChunk", "?$getExistingChunk@ChunkSource@@QEAA?AV?$shared_ptr@VLevelChunk@@@std@@AEBVChunkPos@@@Z"},
        {"Actor::getInterpolatedPosition", "?getInterpolatedPosition@Actor@@QEBA?AVVec3@@M@Z"},
        {"Actor::$getHeadLookVector", "?$getHeadLookVector@Actor@@QEBA?AVVec3@@M@Z"},
        {"BlockType::$getVisualShape", "?$getVisualShape@BlockType@@QEBAAEBVAABB@@AEBVBlock@@AEAV2@@Z"},
        {"BlockType::$getVisualShapeInWorld", "?$getVisualShapeInWorld@BlockType@@QEBAAEBVAABB@@AEBVBlock@@AEBVIConstBlockSource@@AEBVBlockPos@@AEAV2@@Z"},
        {"BlockType::$getLightEmission", "?$getLightEmission@BlockType@@QEBA?AUBrightness@@AEBVBlock@@@Z"},
    };

    for (const auto& s : syms) {
        void* addr = resolve(s.mangled);
        if (addr) {
            const uintptr_t rva = reinterpret_cast<uintptr_t>(addr) - base;
            std::printf("%-36s RVA=0x%08llX  mangled=%s\n", s.label, static_cast<unsigned long long>(rva), s.mangled);
        } else {
            std::printf("%-36s RVA=NOT_FOUND   mangled=%s\n", s.label, s.mangled);
        }
    }
    return 0;
}
