#pragma once

#include <atomic>
#include <cstdint>
#include <d3d12.h>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>
#include <wrl/client.h>

namespace vibrantpt::dxr {

struct ActorPsoLayout {
    uint32_t posSlot    = 0u;
    uint32_t posOffset  = 0u;
    uint32_t posFmt     = 0u; // 0=R32G32B32_FLOAT, 1=R16G16B16A16_FLOAT, 2=R16G16B16A16_SNORM
    uint32_t boneSlot   = 0u;
    uint32_t boneOffset = 0u;
    uint32_t boneFmt    = 0u; // 0=R32_SINT/UINT, 1=R16_SINT/UINT, 2=R8G8B8A8_UINT, 3=R32_FLOAT
    bool     hasBone    = false;
    bool     isInstanced = false;
    uint32_t instSlot   = 1u;
    uint32_t instOff0   = 0u;  // TEXCOORD7
    uint32_t instOff1   = 16u; // TEXCOORD6
    uint32_t instOff2   = 32u; // TEXCOORD5
    uint32_t bonesRegBase = 28u; // 28 (PrevWorld at 384, Bones at 448) or 24 (Bones at 384)
    bool     valid      = false;
};

struct CapturedActorDraw {
    D3D12_GPU_VIRTUAL_ADDRESS cb0GpuVa          = 0ull;
    D3D12_GPU_VIRTUAL_ADDRESS vbGpuVa           = 0ull;
    uint32_t                  vbStride          = 0u;
    uint32_t                  vbSizeBytes       = 0u;
    D3D12_GPU_VIRTUAL_ADDRESS ibGpuVa           = 0ull;
    uint32_t                  ibSizeBytes       = 0u;
    bool                      is16BitIndex      = true;
    D3D12_GPU_VIRTUAL_ADDRESS instVbGpuVa       = 0ull;
    uint32_t                  instVbStride      = 0u;
    uint32_t                  instVbSizeBytes   = 0u;
    uint32_t                  indexCountPerInst = 0u;
    uint32_t                  instanceCount     = 1u;
    uint32_t                  startIndex        = 0u;
    int32_t                   baseVertex        = 0;
    uint32_t                  startInstance     = 0u;
    bool                      isIndexed         = true;
    bool                      cbvFromTable      = false;
    ActorPsoLayout            layout{};
};

struct ActorBlasResult {
    D3D12_GPU_VIRTUAL_ADDRESS blasVa       = 0ull;
    uint32_t                  triCount     = 0u;
    uint32_t                  drawCount    = 0u;
    uint32_t                  cmdListCount = 0u;
};

/// Captures retail Bedrock ActorPrepass draws per-command-list, skins them on GPU via CSActorSkin,
/// and builds a single per-frame PREFER_FAST_BUILD dynamic entity BLAS.
class ActorGeometryCapture {
public:
    static constexpr uint32_t kMaxActorDraws        = 1024u;
    static constexpr uint32_t kMaxActorDrawsPerList = 512u;
    static constexpr uint32_t kMaxActorTris         = 196608u;

    static ActorGeometryCapture& Instance() noexcept;

    bool Initialize(ID3D12Device* device) noexcept;
    void Shutdown() noexcept;

    void RegisterActorPso(ID3D12PipelineState* pso, const D3D12_INPUT_LAYOUT_DESC& inputLayout, const D3D12_SHADER_BYTECODE& vsBytecode) noexcept;
    bool LookupActorPsoLayout(ID3D12PipelineState* pso, ActorPsoLayout& outLayout) const noexcept;

    /// Lightweight CPU descriptor -> CBV GPU VA map for descriptor-table cb0 fallback.
    void RecordCbvDescriptor(SIZE_T cpuDescPtr, D3D12_GPU_VIRTUAL_ADDRESS gpuVa) noexcept;
    void CopyCbvDescriptors(SIZE_T dstStart, SIZE_T srcStart, uint32_t count, uint32_t incSize) noexcept;
    D3D12_GPU_VIRTUAL_ADDRESS LookupCbvDescriptor(SIZE_T cpuDescPtr) const noexcept;
    void ClearCbvDescriptorMap() noexcept;

    void OnCmdListReset(ID3D12GraphicsCommandList* cmdList) noexcept;
    void CaptureDraw(ID3D12GraphicsCommandList* cmdList, const CapturedActorDraw& draw) noexcept;
    void ResetFrameCaptures() noexcept;
    void ResetAllCaptures() noexcept { ResetFrameCaptures(); }

    ActorBlasResult DispatchAndBuildBlas(
        ID3D12GraphicsCommandList* cmdList,
        ID3D12CommandList* const*  submittedLists,
        uint32_t                   actorStartIdx,
        uint32_t                   opaqueDoneIdx,
        const float                cameraPos[3],
        uint32_t                   frameSlot
    ) noexcept;

private:
    ActorGeometryCapture() = default;

    static constexpr uint32_t kBlasSlots = 4u;

    Microsoft::WRL::ComPtr<ID3D12Device>        mDevice;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> mRootSig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> mPso;
    Microsoft::WRL::ComPtr<ID3D12Resource>      mSkinnedVertBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>      mDummySrvBuffer;
    Microsoft::WRL::ComPtr<ID3D12Resource>      mActorBlasBuffer[kBlasSlots];
    Microsoft::WRL::ComPtr<ID3D12Resource>      mActorBlasScratch;
    uint64_t                                    mBlasScratchBytes = 0ull;
    bool                                        mInitialized      = false;

    mutable std::shared_mutex                                   mPsoMutex;
    std::unordered_map<ID3D12PipelineState*, ActorPsoLayout>    mPsoLayouts;
    std::atomic<uint64_t>                                       mPsoLayoutVersion{ 1ull };

    mutable std::shared_mutex                                   mCbvMutex;
    std::unordered_map<SIZE_T, D3D12_GPU_VIRTUAL_ADDRESS>       mCpuCbvMap;

    struct CmdListBucket {
        uint32_t                       frameEpoch = 0u;
        std::vector<CapturedActorDraw> draws;
    };
    std::mutex                                                      mDrawsMutex;
    std::unordered_map<ID3D12GraphicsCommandList*, CmdListBucket>   mCmdListDraws;
    std::vector<CapturedActorDraw>                                  mFrameDraws;
    std::atomic<uint32_t>                                           mFrameEpoch{ 1u };
    uint32_t                                                        mDiagLogCount = 0u;
};

} // namespace vibrantpt::dxr
