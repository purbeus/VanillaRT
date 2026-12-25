#include "dxr/FinalPostPass.h"
#include "hook/D3D12Runtime.h"
#include "hook/RenderDragonFrontend.h"
#include "interop/InteropHost.h"
#include "dxr/FinalPostDXIL.h"
#include "dxr/BloomPrefilterDXIL.h"
#include "dxr/BloomDownsampleDXIL.h"
#include "dxr/BloomUpsampleDXIL.h"
#include "dxr/PostAaDXIL.h"
#include "dxr/HdrBlitVSDXIL.h"
#include "dxr/HdrBlitPSDXIL.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace vibrantpt::dxr {

namespace {

struct alignas(16) FinalPostCBData {
    float    viewProj[16];
    float    invViewProj[16];
    float    camPos[4];
    float    camRight[4];
    float    camUp[4];
    uint32_t outSize[2];
    uint32_t gbufSize[2];
    uint32_t depthInverted;
    uint32_t flags;
    uint32_t bloomQuality;
    uint32_t debugView;
    uint32_t eyeMedium;
    uint32_t dlssMode;
    float    genNormalMult;
    float    bloomStrength;
    float    exposure;
    float    saturation;
    float    underwaterFogDens;
    float    underwaterDistort;
    uint32_t bloomQtrSize[2];
    uint32_t bloomEighthSize[2];
    float    biomeGradeParams[4]; // x=colorGradeTemp (-0.2..+0.2), y=colorGradeSat (~0.85..1.15), z/w=0
    float    postGradeA[4]{ 1.00f, 1.00f, 1.00f, 0.00f }; // x=contrast, y=agxPunch, z=bloomThreshold, w=vignetteStrength
    float    postGradeB[4]{ 0.00f, 1.00f, 1.00f, 0.00f }; // x=shadowLift, y=highlightRolloff, z=underwaterTintStrength, w=bayerLevels
    float    postOpticsA[4]{ 0.85f, 0.35f, 0.75f, 0.06f }; // x=genNormSharpness, y=genNormCrevice, z=purkinjeStr, w=purkinjeThresh
    float    postOpticsB[4]{ 0.80f, 1.00f, 0.65f, 3.50f }; // x=heatShimmerStr, y=heatShimmerSpd, z=starGlareStr, w=starGlareThresh
    float    postGradeC[4]{ 0.20f, 0.98f, 1.00f, 0.00f };  // x=vibrance, y=lowerCurve, z=upperCurve, w=colorTint
    float    postGradeD[4]{ 0.00f, 0.26f, 1.00f, 0.00f };  // x=colorTemp, y=highlightDesat, z=toneMapMode, w=sunEl
    float    postArtA[4]{ 1.00f, 0.75f, 0.55f, 0.00f };    // x=hueShiftStr, y=biomeSplitToneStr, z=shadowHueRampStr, w=biomeTempSign
    float    postArtB[4]{ 0.80f, 0.90f, 1.18f, 0.00f };    // xyz=biomeShadowTint, w=ditherPenumbraStr
    float    postArtC[4]{ 0.80f, 0.85f, 0.75f, 0.00f };    // x=matAwareBevelStr, y=pixelHeatShimmerStr, z=hybridBloomCoreStr, w=reserved
    float    lodParams[4]{ 0.0f, 0.0f, 0.0f, 0.0f };       // x=fadeStart, y=fadeEnd, z=maxLodDist, w=fogDensity
    float    lodFogColor[4]{ 0.0f, 0.0f, 0.0f, 0.0f };     // rgb=fogColor, a=active(fogStart)
    float    sunDirAndRain[4]{ 0.35f, 0.85f, 0.38f, 0.0f };// xyz=unit sunDir, w=rainLevel
    float    sunRadAndMist[4]{ 1.0f, 0.95f, 0.85f, 1.0f }; // rgb=sunRadiance, w=valleyMistStrength
    float    skyZenithAndHum[4]{ 0.2f, 0.4f, 0.8f, 0.5f }; // rgb=skyZenith, w=biomeHumidity
    float    lodClipParams[4]{ 0.0f, 0.0f, 4096.0f, 0.0f };// x=clipOriginX, y=clipOriginZ, z=clipSizeBlocks, w=hasClipmap
    float    lodShadowParams[4]{ 1280.0f, 0.0f, 0.25f, 1.6f }; // x=shadowRadius, y=hasShadowMap, z=timeOfDayNorm, w=sunsetWarmth
};
static_assert(sizeof(FinalPostCBData) == 528u, "FinalPostCBData ABI mismatch");
static_assert(sizeof(FinalPostCBData) <= 768u, "FinalPostCBData must fit within 768-byte CB slice");
static_assert(sizeof(FinalPostCBData) % 16u == 0u, "FinalPostCBData must be 16-byte aligned");

DXGI_FORMAT ResolveDepthSrvFmt(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
        return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS:
    case DXGI_FORMAT_D24_UNORM_S8_UINT:
    case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
    case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_D16_UNORM:
    case DXGI_FORMAT_R16_UNORM:
        return DXGI_FORMAT_R16_UNORM;
    default:
        return DXGI_FORMAT_R32_FLOAT;
    }
}

void CreateTexSRV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format                        = fmt;
    d.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels           = 1u;
    d.Texture2D.MostDetailedMip     = 0u;
    dev->CreateShaderResourceView(res, &d, dst);
}

void CreateTexUAV(ID3D12Device* dev, ID3D12Resource* res, DXGI_FORMAT fmt, D3D12_CPU_DESCRIPTOR_HANDLE dst) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format             = fmt;
    d.ViewDimension      = D3D12_UAV_DIMENSION_TEXTURE2D;
    d.Texture2D.MipSlice = 0u;
    dev->CreateUnorderedAccessView(res, nullptr, &d, dst);
}

bool CreateUavTex2D(
    ID3D12Device*                           dev,
    uint32_t                                w,
    uint32_t                                h,
    DXGI_FORMAT                             fmt,
    D3D12_RESOURCE_STATES                   initState,
    Microsoft::WRL::ComPtr<ID3D12Resource>& outRes
) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width            = w;
    desc.Height           = h;
    desc.DepthOrArraySize = 1u;
    desc.MipLevels        = 1u;
    desc.Format           = fmt;
    desc.SampleDesc.Count = 1u;
    desc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return SUCCEEDED(dev->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &desc, initState, nullptr, IID_PPV_ARGS(outRes.ReleaseAndGetAddressOf())
    ));
}

D3D12_RESOURCE_BARRIER MakeTransition(
    ID3D12Resource*       res,
    D3D12_RESOURCE_STATES beforeState,
    D3D12_RESOURCE_STATES afterState
) noexcept {
    D3D12_RESOURCE_BARRIER b{};
    b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource   = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = beforeState;
    b.Transition.StateAfter  = afterState;
    return b;
}

} // namespace

bool FinalPostPass::Initialize(ID3D12Device* device) {
    if (mInitialized && mDevice.Get() == device) {
        return true;
    }
    Shutdown();
    if (device == nullptr) {
        return false;
    }
    mDevice = device;

    D3D12_DESCRIPTOR_RANGE srvRange{};
    srvRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srvRange.NumDescriptors                    = kSrvCountPerSub; // t0..t18
    srvRange.BaseShaderRegister                = 0u;
    srvRange.RegisterSpace                     = 0u;
    srvRange.OffsetInDescriptorsFromTableStart = 0u;

    D3D12_DESCRIPTOR_RANGE uavRange{};
    uavRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uavRange.NumDescriptors                    = 1u; // u0
    uavRange.BaseShaderRegister                = 0u;
    uavRange.RegisterSpace                     = 0u;
    uavRange.OffsetInDescriptorsFromTableStart = 0u;

    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[0].Descriptor.ShaderRegister = 0u; // b0
    params[0].Descriptor.RegisterSpace  = 0u;
    params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1u;
    params[1].DescriptorTable.pDescriptorRanges   = &srvRange;
    params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[2].DescriptorTable.NumDescriptorRanges = 1u;
    params[2].DescriptorTable.pDescriptorRanges   = &uavRange;
    params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    samplers[0].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[0].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].ShaderRegister   = 0u; // s0
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    samplers[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samplers[1].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[1].ShaderRegister   = 1u; // s1
    samplers[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rsDesc{};
    rsDesc.NumParameters     = 3u;
    rsDesc.pParameters       = params;
    rsDesc.NumStaticSamplers = 2u;
    rsDesc.pStaticSamplers   = samplers;
    rsDesc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> serialized, errors;
    if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
        FAILED(mDevice->CreateRootSignature(0u, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&mRootSignature)))) {
        Shutdown();
        return false;
    }

    auto makePso = [&](const void* bc, size_t len, Microsoft::WRL::ComPtr<ID3D12PipelineState>& outPso) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature     = mRootSignature.Get();
        pd.CS.pShaderBytecode = bc;
        pd.CS.BytecodeLength  = len;
        return SUCCEEDED(mDevice->CreateComputePipelineState(&pd, IID_PPV_ARGS(&outPso)));
    };
    if (!makePso(kFinalPostDXIL,       sizeof(kFinalPostDXIL),       mPipelineState) ||
        !makePso(kBloomPrefilterDXIL,  sizeof(kBloomPrefilterDXIL),  mBloomPrefilterPSO) ||
        !makePso(kBloomDownsampleDXIL, sizeof(kBloomDownsampleDXIL), mBloomDownsamplePSO) ||
        !makePso(kBloomUpsampleDXIL,   sizeof(kBloomUpsampleDXIL),   mBloomUpsamplePSO) ||
        !makePso(kPostAaDXIL,          sizeof(kPostAaDXIL),          mPostAaPSO)) {
        Shutdown();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
    heapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = kFrameSlots * kDescriptorsPerSlot;
    heapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(mDevice->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&mDescriptorHeap)))) {
        Shutdown();
        return false;
    }

    // Graphics fullscreen-triangle blit pipeline (mHdrTarget RGBA16F -> deferredHdr R11G11B10F)
    D3D12_DESCRIPTOR_RANGE blitSrvRange{};
    blitSrvRange.RangeType                         = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    blitSrvRange.NumDescriptors                    = 1u;
    blitSrvRange.BaseShaderRegister                = 0u;
    blitSrvRange.RegisterSpace                     = 0u;
    blitSrvRange.OffsetInDescriptorsFromTableStart = 0u;

    D3D12_ROOT_PARAMETER blitParam{};
    blitParam.ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    blitParam.DescriptorTable.NumDescriptorRanges = 1u;
    blitParam.DescriptorTable.pDescriptorRanges   = &blitSrvRange;
    blitParam.ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC blitRsDesc{};
    blitRsDesc.NumParameters     = 1u;
    blitRsDesc.pParameters       = &blitParam;
    blitRsDesc.NumStaticSamplers = 0u;
    blitRsDesc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    Microsoft::WRL::ComPtr<ID3DBlob> blitSer, blitErr;
    if (FAILED(D3D12SerializeRootSignature(&blitRsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blitSer, &blitErr)) ||
        FAILED(mDevice->CreateRootSignature(0u, blitSer->GetBufferPointer(), blitSer->GetBufferSize(), IID_PPV_ARGS(&mBlitRootSignature)))) {
        Shutdown();
        return false;
    }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC blitPso{};
    blitPso.pRootSignature                = mBlitRootSignature.Get();
    blitPso.VS.pShaderBytecode            = kHdrBlitVSDXIL;
    blitPso.VS.BytecodeLength             = sizeof(kHdrBlitVSDXIL);
    blitPso.PS.pShaderBytecode            = kHdrBlitPSDXIL;
    blitPso.PS.BytecodeLength             = sizeof(kHdrBlitPSDXIL);
    blitPso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    blitPso.SampleMask                    = UINT_MAX;
    blitPso.RasterizerState.FillMode      = D3D12_FILL_MODE_SOLID;
    blitPso.RasterizerState.CullMode      = D3D12_CULL_MODE_NONE;
    blitPso.RasterizerState.DepthClipEnable = FALSE;
    blitPso.DepthStencilState.DepthEnable = FALSE;
    blitPso.DepthStencilState.StencilEnable = FALSE;
    blitPso.PrimitiveTopologyType         = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    blitPso.NumRenderTargets              = 1u;
    blitPso.RTVFormats[0]                 = DXGI_FORMAT_R11G11B10_FLOAT;
    blitPso.SampleDesc.Count              = 1u;
    if (FAILED(mDevice->CreateGraphicsPipelineState(&blitPso, IID_PPV_ARGS(&mBlitPSO)))) {
        Shutdown();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC blitSrvHeapDesc{};
    blitSrvHeapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    blitSrvHeapDesc.NumDescriptors = kFrameSlots;
    blitSrvHeapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(mDevice->CreateDescriptorHeap(&blitSrvHeapDesc, IID_PPV_ARGS(&mBlitSrvHeap)))) {
        Shutdown();
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC blitRtvHeapDesc{};
    blitRtvHeapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    blitRtvHeapDesc.NumDescriptors = 1u;
    blitRtvHeapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(mDevice->CreateDescriptorHeap(&blitRtvHeapDesc, IID_PPV_ARGS(&mBlitRtvHeap)))) {
        Shutdown();
        return false;
    }

    D3D12_HEAP_PROPERTIES upHeap{};
    upHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC cbDesc{};
    cbDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    cbDesc.Width            = static_cast<uint64_t>(kFrameSlots) * kCbSlotBytes;
    cbDesc.Height           = 1u;
    cbDesc.DepthOrArraySize = 1u;
    cbDesc.MipLevels        = 1u;
    cbDesc.SampleDesc.Count = 1u;
    cbDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(mDevice->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &cbDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mCbUpload)))) {
        Shutdown();
        return false;
    }
    const D3D12_RANGE emptyRead{ 0u, 0u };
    if (FAILED(mCbUpload->Map(0u, &emptyRead, reinterpret_cast<void**>(&mMappedCb)))) {
        Shutdown();
        return false;
    }

    D3D12_HEAP_PROPERTIES defHeap{};
    defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC dummyDesc{};
    dummyDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    dummyDesc.Width            = 1u;
    dummyDesc.Height           = 1u;
    dummyDesc.DepthOrArraySize = 1u;
    dummyDesc.MipLevels        = 1u;
    dummyDesc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    dummyDesc.SampleDesc.Count = 1u;
    if (FAILED(mDevice->CreateCommittedResource(
            &defHeap, D3D12_HEAP_FLAG_NONE, &dummyDesc,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&mDummyTex)))) {
        Shutdown();
        return false;
    }

    mDescriptorSize = mDevice->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    mSlotCursor     = 0u;
    mBlitSlotCursor = 0u;
    mInitialized    = true;
    return true;
}

void FinalPostPass::Shutdown() noexcept {
    if (mCbUpload && mMappedCb != nullptr) {
        mCbUpload->Unmap(0u, nullptr);
        mMappedCb = nullptr;
    }
    mHdrTarget.Reset();
    mDeferredHdrSnap.Reset();
    mHasValidPreBlitSnap = false;
    mBloomQtrA.Reset();
    mBloomEighth.Reset();
    mBloomQtrB.Reset();
    mPostAaScratch.Reset();
    mDummyTex.Reset();
    mCbUpload.Reset();
    mBlitRtvHeap.Reset();
    mBlitSrvHeap.Reset();
    mDescriptorHeap.Reset();
    mBlitPSO.Reset();
    mBlitRootSignature.Reset();
    mPostAaPSO.Reset();
    mBloomUpsamplePSO.Reset();
    mBloomDownsamplePSO.Reset();
    mBloomPrefilterPSO.Reset();
    mPipelineState.Reset();
    mRootSignature.Reset();
    mDevice.Reset();
    mScratchW       = 0u;
    mScratchH       = 0u;
    mBloomQtrW      = 0u;
    mBloomQtrH      = 0u;
    mBloomEighthW   = 0u;
    mBloomEighthH   = 0u;
    mDescriptorSize = 0u;
    mSlotCursor     = 0u;
    mBlitSlotCursor = 0u;
    mPrebakedBloomA = nullptr;
    mPrebakedW      = 0u;
    mPrebakedH      = 0u;
    mInitialized    = false;
}

void FinalPostPass::DeferReleaseSizedResources() noexcept {
    mHdrTarget.Reset();
    mDeferredHdrSnap.Reset();
    mHasValidPreBlitSnap = false;
    mBloomQtrA.Reset();
    mBloomEighth.Reset();
    mBloomQtrB.Reset();
    mPostAaScratch.Reset();
    mScratchW     = 0u;
    mScratchH     = 0u;
    mBloomQtrW    = 0u;
    mBloomQtrH    = 0u;
    mBloomEighthW = 0u;
    mBloomEighthH = 0u;
    mPrebakedBloomA = nullptr;
    mPrebakedW      = 0u;
    mPrebakedH      = 0u;
}

bool FinalPostPass::EnsureSizedResources(uint32_t width, uint32_t height) {
    if (mHdrTarget && mDeferredHdrSnap && mBloomQtrA && mBloomEighth && mBloomQtrB && mScratchW == width && mScratchH == height) {
        return true;
    }
    DeferReleaseSizedResources();
    if (!mDevice || width == 0u || height == 0u) {
        return false;
    }
    const uint32_t qW = std::max(1u, (width + 3u) / 4u);
    const uint32_t qH = std::max(1u, (height + 3u) / 4u);
    const uint32_t eW = std::max(1u, (qW + 1u) / 2u);
    const uint32_t eH = std::max(1u, (qH + 1u) / 2u);

    const bool ok =
        CreateUavTex2D(mDevice.Get(), width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,           mHdrTarget) &&
        CreateUavTex2D(mDevice.Get(), width, height, DXGI_FORMAT_R11G11B10_FLOAT,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mDeferredHdrSnap) &&
        CreateUavTex2D(mDevice.Get(), qW,    qH,     DXGI_FORMAT_R11G11B10_FLOAT,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,    mBloomQtrA) &&
        CreateUavTex2D(mDevice.Get(), eW,    eH,     DXGI_FORMAT_R11G11B10_FLOAT,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,    mBloomEighth) &&
        CreateUavTex2D(mDevice.Get(), qW,    qH,     DXGI_FORMAT_R11G11B10_FLOAT,    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,    mBloomQtrB);
    if (!ok) {
        DeferReleaseSizedResources();
        return false;
    }
    mScratchW     = width;
    mScratchH     = height;
    mBloomQtrW    = qW;
    mBloomQtrH    = qH;
    mBloomEighthW = eW;
    mBloomEighthH = eH;
    return true;
}

ID3D12Resource* FinalPostPass::PrepareHdrTarget(ID3D12Device* device, uint32_t width, uint32_t height) {
    if (!Initialize(device)) {
        return nullptr;
    }
    if (!EnsureSizedResources(width, height)) {
        return nullptr;
    }
    return mHdrTarget.Get();
}

bool FinalPostPass::BlitHdrToRenderTarget(
    ID3D12GraphicsCommandList* cmdList,
    ID3D12Resource*            dstRt,
    D3D12_RESOURCE_STATES      dstRtInitialState,
    uint32_t                   width,
    uint32_t                   height
) {
    if (!mInitialized || cmdList == nullptr || dstRt == nullptr || width == 0u || height == 0u) {
        return false;
    }
    if (!EnsureSizedResources(width, height) || !mHdrTarget || !mBlitPSO || !mBlitRootSignature || !mBlitSrvHeap || !mBlitRtvHeap) {
        return false;
    }

    const uint32_t blitSlot = mBlitSlotCursor % kFrameSlots;
    mBlitSlotCursor         = (mBlitSlotCursor + 1u) % kFrameSlots;

    const bool canSnap = (mDeferredHdrSnap != nullptr && dstRt->GetDesc().Format == DXGI_FORMAT_R11G11B10_FLOAT);
    D3D12_CPU_DESCRIPTOR_HANDLE srvCpu = mBlitSrvHeap->GetCPUDescriptorHandleForHeapStart();
    srvCpu.ptr += static_cast<SIZE_T>(blitSlot) * mDescriptorSize;
    D3D12_GPU_DESCRIPTOR_HANDLE srvGpu = mBlitSrvHeap->GetGPUDescriptorHandleForHeapStart();
    srvGpu.ptr += static_cast<UINT64>(blitSlot) * mDescriptorSize;
    CreateTexSRV(mDevice.Get(), mHdrTarget.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, srvCpu);

    const D3D12_CPU_DESCRIPTOR_HANDLE rtvCpu = mBlitRtvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
    rtvDesc.Format        = dstRt->GetDesc().Format;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    mDevice->CreateRenderTargetView(dstRt, &rtvDesc, rtvCpu);

    if (canSnap) {
        D3D12_RESOURCE_BARRIER cpPre[2]{};
        uint32_t cpPreN = 0u;
        if (dstRtInitialState != D3D12_RESOURCE_STATE_COPY_SOURCE) cpPre[cpPreN++] = MakeTransition(dstRt, dstRtInitialState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cpPre[cpPreN++] = MakeTransition(mDeferredHdrSnap.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        cmdList->ResourceBarrier(cpPreN, cpPre);
        cmdList->CopyResource(mDeferredHdrSnap.Get(), dstRt);
        mHasValidPreBlitSnap = true;
        D3D12_RESOURCE_BARRIER pre[3]{};
        pre[0] = MakeTransition(dstRt, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        pre[1] = MakeTransition(mDeferredHdrSnap.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        pre[2] = MakeTransition(mHdrTarget.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(3u, pre);
    } else {
        D3D12_RESOURCE_BARRIER pre[2]{};
        uint32_t preCount = 0u;
        if (dstRtInitialState != D3D12_RESOURCE_STATE_RENDER_TARGET) pre[preCount++] = MakeTransition(dstRt, dstRtInitialState, D3D12_RESOURCE_STATE_RENDER_TARGET);
        pre[preCount++] = MakeTransition(mHdrTarget.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(preCount, pre);
    }

    D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
    D3D12_RECT     sc{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    cmdList->RSSetViewports(1u, &vp);
    cmdList->RSSetScissorRects(1u, &sc);
    cmdList->OMSetRenderTargets(1u, &rtvCpu, FALSE, nullptr);

    ID3D12DescriptorHeap* heaps[] = { mBlitSrvHeap.Get() };
    cmdList->SetDescriptorHeaps(1u, heaps);
    cmdList->SetGraphicsRootSignature(mBlitRootSignature.Get());
    cmdList->SetGraphicsRootDescriptorTable(0u, srvGpu);
    cmdList->SetPipelineState(mBlitPSO.Get());
    cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmdList->DrawInstanced(3u, 1u, 0u, 0u);

    D3D12_RESOURCE_BARRIER post[2]{};
    uint32_t postCount = 0u;
    post[postCount++] = MakeTransition(mHdrTarget.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (dstRtInitialState != D3D12_RESOURCE_STATE_RENDER_TARGET) {
        post[postCount++] = MakeTransition(dstRt, D3D12_RESOURCE_STATE_RENDER_TARGET, dstRtInitialState);
    }
    cmdList->ResourceBarrier(postCount, post);
    return true;
}

void FinalPostPass::Dispatch(
    ID3D12GraphicsCommandList*          cmdList,
    const abi::VibrantPtFrameResources&      nativeRes,
    ID3D12Resource*                     rawHdrColor0,
    bool                                hdrAlreadyInInternalTarget,
    const camera::CameraHistoryTracker& camera,
    const core::VibrantPtSettings&      settings,
    int                                 eyeMedium,
    float                               frameTimeSec,
    float                               biomeGradeTemp,
    float                               biomeGradeSat,
    ID3D12Resource*                     specAlbedoRes,
    ID3D12Resource*                     externalHdrInput,
    ID3D12Resource*                     handDepthInput,
    const camera::JitterSample&         gbufJitter,
    ID3D12Resource*                     nativeAlbedoInput,
    ID3D12Resource*                     nativeDepthInput,
    const BedrockLodOutputsV1*          lodOutputs
) {
    if (!mInitialized || cmdList == nullptr || !nativeRes.IsComplete()) {
        return;
    }
    const uint32_t outW = nativeRes.outputWidth;
    const uint32_t outH = nativeRes.outputHeight;
    if (outW == 0u || outH == 0u || !EnsureSizedResources(outW, outH)) {
        return;
    }

    // 1. Resolve HDR source (external R11G11B10F target after forward PBR, or internal mHdrTarget)
    const bool bindPreFwdHdr = (externalHdrInput != nullptr) && (std::clamp(settings.debugView, 0, 7) == 0);
    ID3D12Resource* srcHdrRes = mHdrTarget.Get();
    DXGI_FORMAT     srcHdrFmt = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (externalHdrInput != nullptr) {
        srcHdrRes = externalHdrInput;
        srcHdrFmt = externalHdrInput->GetDesc().Format;
        if (bindPreFwdHdr) {
            D3D12_RESOURCE_BARRIER b = MakeTransition(
                mHdrTarget.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
            );
            cmdList->ResourceBarrier(1u, &b);
        }
    } else if (hdrAlreadyInInternalTarget) {
        D3D12_RESOURCE_BARRIER b = MakeTransition(
            mHdrTarget.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
        );
        cmdList->ResourceBarrier(1u, &b);
    } else {
        D3D12_RESOURCE_BARRIER preCopy[2] = {
            MakeTransition(nativeRes.colortex5, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
            MakeTransition(mHdrTarget.Get(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST)
        };
        cmdList->ResourceBarrier(2u, preCopy);
        cmdList->CopyResource(mHdrTarget.Get(), nativeRes.colortex5);
        D3D12_RESOURCE_BARRIER postCopy[2] = {
            MakeTransition(nativeRes.colortex5, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
            MakeTransition(mHdrTarget.Get(),    D3D12_RESOURCE_STATE_COPY_DEST,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
        };
        cmdList->ResourceBarrier(2u, postCopy);
    }

    // 2. Populate CB
    const uint32_t slot      = mSlotCursor % kFrameSlots;
    mSlotCursor              = (mSlotCursor + 1u) % kFrameSlots;
    const uint32_t baseIndex = slot * kDescriptorsPerSlot;

    abi::FrameConstants fc{};
    camera.FillFrameConstants(fc, camera::JitterSample{}, 0u, outW, outH, outW, outH, 0u);

    FinalPostCBData cb{};
    std::memcpy(cb.viewProj,    fc.viewProj,    sizeof(cb.viewProj));
    std::memcpy(cb.invViewProj, fc.invViewProj, sizeof(cb.invViewProj));
    cb.camPos[0]    = fc.cameraPos[0];
    cb.camPos[1]    = fc.cameraPos[1];
    cb.camPos[2]    = fc.cameraPos[2];
    cb.camPos[3]    = camera.NearPlane();
    cb.camRight[0]  = camera.CameraRight()[0];
    cb.camRight[1]  = camera.CameraRight()[1];
    cb.camRight[2]  = camera.CameraRight()[2];
    cb.camRight[3]  = camera.FarPlane();
    cb.camUp[0]     = camera.CameraUp()[0];
    cb.camUp[1]     = camera.CameraUp()[1];
    cb.camUp[2]     = camera.CameraUp()[2];
    cb.camUp[3]     = frameTimeSec;
    const D3D12_RESOURCE_DESC gbufDesc = nativeRes.colortex1->GetDesc();
    cb.outSize[0]   = outW;
    cb.outSize[1]   = outH;
    cb.gbufSize[0]  = static_cast<uint32_t>(gbufDesc.Width);
    cb.gbufSize[1]  = gbufDesc.Height;
    cb.depthInverted = fc.depthInverted;
    const bool smoothPt = (settings.renderType == 1);
    const bool hasLod = (lodOutputs != nullptr && lodOutputs->hasValidOutput != 0u &&
                         lodOutputs->lodColor != nullptr && lodOutputs->lodLinearDepth != nullptr &&
                         lodOutputs->lodColor->GetDesc().Width == outW && lodOutputs->lodColor->GetDesc().Height == outH &&
                         lodOutputs->lodLinearDepth->GetDesc().Width == outW && lodOutputs->lodLinearDepth->GetDesc().Height == outH);
    const bool hasLodClip = hasLod && (lodOutputs->structSize >= sizeof(BedrockLodOutputsV1)) &&
                            (lodOutputs->heightClipmapTex != nullptr) && (lodOutputs->clipSizeBlocks > 64.0f);
    const bool hasLodShad = hasLod && (lodOutputs->structSize >= sizeof(BedrockLodOutputsV1)) &&
                            (lodOutputs->distantShadowMapTex != nullptr);
    cb.flags =
        ((!smoothPt && settings.lightingPipeline == 0 && settings.enablePostDlssSnap) ? (1u << 0) : 0u) |
        ((!smoothPt && settings.enableGeneratedNormals) ? (1u << 1) : 0u) |
        (settings.enableBloom            ? (1u << 2) : 0u) |
        (settings.enableUnderwaterFx     ? (1u << 3) : 0u) |
        (settings.showVersionBadge       ? (1u << 4) : 0u) |
        ((!smoothPt && settings.lightingPipeline == 0 && settings.bayerCrush) ? (1u << 5) : 0u) |
        (hook::RenderDragonFrontend::Instance().IsRenderDragonPrimary() ? abi::kFinalPostFlagD3D12YDown : 0u) |
        (bindPreFwdHdr ? (1u << 7) : 0u) | ((handDepthInput != nullptr) ? (1u << 8) : 0u) |
        ((static_cast<uint32_t>(std::clamp(settings.postAaMode, 0, 2)) & 3u) << 9u) |
        ((static_cast<uint32_t>(std::clamp(settings.selectionOutlineMode, 0, 3)) & 3u) << 11u) |
        ((!smoothPt && settings.enableHueShift && settings.hueShiftStrength > 0.005f) ? (1u << 13) : 0u) |
        ((static_cast<uint32_t>(std::clamp(settings.hueShiftStrength * 127.5f + 0.5f, 0.0f, 255.0f)) & 0xFFu) << 14u) |
        ((nativeAlbedoInput != nullptr && nativeDepthInput != nullptr && nativeAlbedoInput->GetDesc().Width == outW && nativeAlbedoInput->GetDesc().Height == outH && nativeDepthInput->GetDesc().Width == outW && nativeDepthInput->GetDesc().Height == outH) ? (1u << 22) : 0u) |
        (hasLod ? (1u << 23) : 0u) |
        ((hasLod && settings.lodEdgeDecontaminate) ? abi::kFinalPostFlagLodEdgeDecontam : 0u) |
        ((hasLod && settings.enablePhysicalAtmosphere) ? abi::kFinalPostFlagPhysicalAtmo : 0u) |
        ((hasLod && settings.enableValleyMist) ? abi::kFinalPostFlagValleyMist : 0u) |
        ((hasLod && settings.enableAlpenglow) ? abi::kFinalPostFlagAlpenglow : 0u) |
        ((hasLod && settings.enableLodGodrays && hasLodClip) ? abi::kFinalPostFlagLodGodrays : 0u);
    cb.bloomQuality       = static_cast<uint32_t>(std::clamp(settings.bloomQuality, 0, 2));
    cb.debugView          = static_cast<uint32_t>(std::clamp(settings.debugView, 0, 7));
    cb.eyeMedium          = static_cast<uint32_t>(std::clamp(eyeMedium, 0, 2));
    cb.dlssMode           = static_cast<uint32_t>(std::clamp(settings.dlssMode, 0, 4));
    cb.genNormalMult      = settings.generatedNormalMult;
    cb.bloomStrength      = settings.bloomStrength;
    cb.exposure           = settings.exposurePct;
    cb.saturation         = settings.saturationPct;
    cb.underwaterFogDens  = settings.underwaterFogDensity;
    cb.underwaterDistort  = settings.underwaterDistortion;
    cb.bloomQtrSize[0]    = mBloomQtrW;
    cb.bloomQtrSize[1]    = mBloomQtrH;
    cb.bloomEighthSize[0]  = mBloomEighthW;
    cb.bloomEighthSize[1]  = mBloomEighthH;
    cb.biomeGradeParams[0] = biomeGradeTemp;
    cb.biomeGradeParams[1] = biomeGradeSat;
    cb.biomeGradeParams[2] = gbufJitter.xPx;
    cb.biomeGradeParams[3] = gbufJitter.yPx;
    cb.postGradeA[0] = settings.contrastPct;
    cb.postGradeA[1] = settings.agxPunch;
    cb.postGradeA[2] = settings.bloomThreshold;
    cb.postGradeA[3] = settings.vignetteStrength;
    cb.postGradeB[0] = settings.shadowLift;
    cb.postGradeB[1] = settings.highlightRolloff;
    cb.postGradeB[2] = settings.underwaterTintStrength;
    cb.postGradeB[3] = settings.bayerLevels; // WO-020: Stage D Bayer crush levels (N-1)
    cb.postGradeC[0] = settings.vibrance;
    cb.postGradeC[1] = settings.lowerCurve;
    cb.postGradeC[2] = settings.upperCurve;
    cb.postGradeC[3] = settings.colorTint;
    cb.postGradeD[0] = settings.colorTemp;
    cb.postGradeD[1] = settings.highlightDesat;
    cb.postGradeD[2] = static_cast<float>(settings.toneMapMode);
    cb.postGradeD[3] = fc.sunRadiance[3]; // signed sun elevation sin(theta) (-1..+1)
    cb.postOpticsA[0] = settings.generatedNormalSharpness;
    cb.postOpticsA[1] = settings.generatedNormalCrevice;
    cb.postOpticsA[2] = settings.purkinjeStrength;
    cb.postOpticsA[3] = settings.purkinjeThreshold;
    cb.postOpticsB[0] = settings.heatShimmerStrength;
    cb.postOpticsB[1] = settings.heatShimmerSpeed;
    cb.postOpticsB[2] = settings.starGlareStrength;
    cb.postOpticsB[3] = settings.starGlareThreshold;
    auto lerpF = [](float a, float b, float t) noexcept { return a + (b - a) * t; };
    cb.postArtA[0] = (!smoothPt && settings.enableHueShift)       ? settings.hueShiftStrength  : 0.0f;
    cb.postArtA[1] = (!smoothPt && settings.enableBiomeSplitTone) ? settings.biomeSplitToneStr : 0.0f;
    cb.postArtA[2] = (!smoothPt && settings.enableShadowHueRamp)  ? settings.shadowHueRampStr  : 0.0f;
    cb.postArtA[3] = std::clamp(biomeGradeTemp * 5.0f, -1.0f, 1.0f);
    const float bWarm  = std::clamp(biomeGradeTemp * 5.0f, -1.0f, 1.0f);
    const float bDesat = std::clamp((1.0f - biomeGradeSat) * 2.5f, 0.0f, 1.0f);
    cb.postArtB[0] = lerpF(lerpF(0.76f, 0.82f, 0.5f + 0.5f * bWarm), 0.88f, bDesat * 0.55f);
    cb.postArtB[1] = lerpF(lerpF(0.88f, 0.96f, 0.5f + 0.5f * bWarm), 0.84f, bDesat * 0.55f);
    cb.postArtB[2] = lerpF(lerpF(1.22f, 1.10f, 0.5f + 0.5f * bWarm), 1.14f, bDesat * 0.55f);
    cb.postArtB[3] = 0.0f;
    cb.postArtC[0] = (!smoothPt && settings.enableMatAwareBevels)   ? settings.matAwareBevelStr    : 0.0f;
    cb.postArtC[1] = (!smoothPt && settings.enablePixelHeatShimmer) ? settings.pixelHeatShimmerStr : 0.0f;
    cb.postArtC[2] = (!smoothPt && settings.enableHybridBloom)      ? settings.hybridBloomCoreStr  : 0.0f;
    cb.postArtC[3] = static_cast<float>(core::SettingsStore::Instance().Telemetry().activeDimensionId);
    if (hasLod) {
        float baLive[28]{};
        hook::D3D12Runtime::GetLiveBiomeAtmosphere(baLive);
        const int dimId = core::SettingsStore::Instance().Telemetry().activeDimensionId;
        const float bFogDens = std::clamp(baLive[19], 0.40f, 1.80f);
        auto smoothF = [](float e0, float e1, float x) noexcept {
            const float u = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
            return u * u * (3.0f - 2.0f * u);
        };

        float fogCol[3]{ lodOutputs->fogColor[0], lodOutputs->fogColor[1], lodOutputs->fogColor[2] };
        const float detNatBlks      = std::clamp(interop::InteropHost::Instance().DetectedNativeDistBlocks(), 96.0f, 1024.0f);
        const float lodRain         = std::clamp(fc.skyZenith[3], 0.0f, 1.0f);
        const float lodRainFogBoost = 1.0f + lodRain * 0.85f;
        float fogStart      = std::max(48.0f, detNatBlks * 0.40f);
        float effAerialDens = settings.distanceFog ? (std::max(lodOutputs->fogDensity, 0.0f) * lodRainFogBoost * bFogDens) : 0.0f;

        if (dimId == 1) {
            // Exact Nether dome haze parity with ApplyOutdoorFog (composite_shared.hlsli)
            fogCol[0] = baLive[16] * 0.145f * 1.08f;
            fogCol[1] = baLive[17] * 0.145f * 1.08f;
            fogCol[2] = baLive[18] * 0.145f * 1.08f;
            fogStart  = 16.0f;
            const float nBFogD = std::clamp(0.66f + (baLive[19] - 1.0f) * 0.40f, 0.35f, 1.32f);
            const float nDistS = nBFogD * std::clamp(0.62f + settings.distFogDensity * 0.36f, 0.30f, 1.45f);
            effAerialDens      = 0.0080f * nDistS;
        } else if (dimId == 2) {
            // Exact End horizon haze parity with ApplyOutdoorFog (composite_shared.hlsli)
            fogCol[0] = 0.0095f;
            fogCol[1] = 0.0035f;
            fogCol[2] = 0.0210f;
            fogStart  = 24.0f;
            const float eDistS = std::clamp(baLive[19], 0.40f, 1.50f) * std::clamp(0.65f + settings.distFogDensity * 0.32f, 0.35f, 1.35f);
            effAerialDens      = 0.0062f * eDistS;
        } else {
            // Exact Overworld EvaluateSkyNoCloudsEx(horizon, d.y=0.02) + rain overcast parity with ApplyOutdoorFog!
            const float sunEl  = fc.sunRadiance[3];
            const float rain   = lodRain;
            const float noonT  = smoothF(0.14f, 0.62f, sunEl);
            const float invNoon = 1.0f - noonT;
            const float nightF = std::clamp((-sunEl - 0.02f) / 0.14f, 0.0f, 1.0f);
            const float twilight = std::clamp(1.0f - std::fabs(sunEl - 0.03f) / 0.20f, 0.0f, 1.0f) *
                                   smoothF(-0.15f, -0.02f, sunEl) * (1.0f - 0.60f * rain);
            const float dayFactor = std::clamp(sunEl * 2.5f + 0.35f, 0.0f, 1.0f);
            const float sw = settings.sunsetWarmth;

            float zenCol[3] = { fc.skyZenith[0] * 0.92f, fc.skyZenith[1] * 1.02f, fc.skyZenith[2] * 1.18f };
            const float twiW = invNoon * 0.45f * (1.0f - 0.70f * rain);
            float horCol[3] = {
                lerpF(fc.skyHorizon[0] * 1.08f, 1.38f * sw, twiW),
                lerpF(fc.skyHorizon[1] * 1.04f, 0.86f * sw, twiW),
                lerpF(fc.skyHorizon[2] * 1.06f, 0.50f * sw, twiW)
            };
            const float zLuma = zenCol[0] * 0.2126f + zenCol[1] * 0.7152f + zenCol[2] * 0.0722f;
            const float hLuma = horCol[0] * 0.2126f + horCol[1] * 0.7152f + horCol[2] * 0.0722f;
            constexpr float kBlueTinge[3]{ 0.32f, 0.54f, 1.00f };
            for (int i = 0; i < 3; ++i) {
                const float bZen = lerpF(baLive[0 + i], kBlueTinge[i], 0.15f) * std::max(zLuma * 1.45f, 0.18f * (1.0f - 0.65f * rain));
                const float bHor = baLive[4 + i] * std::max(hLuma * 1.15f, 0.12f * (1.0f - 0.65f * rain));
                zenCol[i] = lerpF(zenCol[i], bZen, 0.85f * dayFactor * (1.0f - 0.55f * rain));
                horCol[i] = lerpF(horCol[i], bHor, 0.85f * dayFactor * (1.0f - 0.55f * rain));
            }
            // Horizon elevation d.y = 0.02 -> vGrad = 0.98^1.85 ≈ 0.963, hGrad = 0.98^3.4 ≈ 0.934
            // Tamed warm golden-peach / muted-rose twilight palette (1:1 parity with sky.hlsli)
            constexpr float kTwiZen[3]{ 0.036f, 0.044f, 0.235f };
            constexpr float kTwiMid[3]{ 0.340f, 0.190f, 0.285f };
            const float kTwiHor[3]{ 1.120f * sw, 0.500f * sw, 0.215f * sw };
            constexpr float kNightZen[3]{ 0.0009f, 0.0030f, 0.0076f };
            constexpr float kNightMid[3]{ 0.0042f, 0.0105f, 0.0198f };
            constexpr float kNightHor[3]{ 0.0150f, 0.0275f, 0.0425f };
            const float dayMidW = smoothF(0.06f, 0.35f, sunEl);
            const float bFogLuma = std::max(baLive[16] * 0.2126f + baLive[17] * 0.7152f + baLive[18] * 0.0722f, 0.05f);
            const float nightMist = std::clamp((-sunEl - 0.01f) / 0.14f, 0.0f, 1.0f);
            for (int i = 0; i < 3; ++i) {
                const float dayMid = lerpF(zenCol[i] * 1.18f, horCol[i] * 0.98f, 0.52f);
                const float daySky = lerpF(lerpF(zenCol[i], dayMid, 0.963f), horCol[i], 0.934f);
                const float twiSky = lerpF(lerpF(kTwiZen[i], kTwiMid[i], 0.969f), kTwiHor[i], 0.937f);
                const float nitSky = lerpF(lerpF(kNightZen[i], kNightMid[i], 0.965f), kNightHor[i], 0.930f);
                float c = lerpF(lerpF(daySky, nitSky, nightF), twiSky, twilight * 0.92f);
                const float bFogTint = baLive[16 + i] / bFogLuma;
                c = lerpF(c, c * bFogTint, 0.22f * dayMidW);
                if (nightMist > 0.01f) {
                    c = lerpF(c, kNightHor[i] * baLive[16 + i], 0.35f * nightMist);
                }
                fogCol[i] = std::max(c, 0.0f);
            }
            if (rain > 0.01f) {
                const float fLuma = fogCol[0] * 0.2126f + fogCol[1] * 0.7152f + fogCol[2] * 0.0722f;
                const float rainDark = 1.0f - 0.38f * rain;
                fogCol[0] = lerpF(fogCol[0], fLuma * 0.92f, 0.55f * rain) * rainDark;
                fogCol[1] = lerpF(fogCol[1], fLuma * 0.97f, 0.55f * rain) * rainDark;
                fogCol[2] = lerpF(fogCol[2], fLuma * 1.06f, 0.55f * rain) * rainDark;
            }
            if (nightMist > 0.01f) {
                const float nmDens = std::max(effAerialDens * 2.0f, 0.0018f);
                effAerialDens = lerpF(effAerialDens, std::max(effAerialDens, nmDens * 0.55f), nightMist);
            }
        }

        cb.lodParams[0]   = lodOutputs->fadeStartBlocks;
        cb.lodParams[1]   = lodOutputs->fadeEndBlocks;
        cb.lodParams[2]   = lodOutputs->maxLodDistBlocks;
        cb.lodParams[3]   = effAerialDens;
        cb.lodFogColor[0] = fogCol[0];
        cb.lodFogColor[1] = fogCol[1];
        cb.lodFogColor[2] = fogCol[2];
        cb.lodFogColor[3] = fogStart; // >= 16.0f (active > 0.5 AND exact shared fogStart!)

        cb.sunDirAndRain[0]   = fc.sunDir[0];
        cb.sunDirAndRain[1]   = fc.sunDir[1];
        cb.sunDirAndRain[2]   = fc.sunDir[2];
        cb.sunDirAndRain[3]   = lodRain;
        cb.sunRadAndMist[0]   = fc.sunRadiance[0];
        cb.sunRadAndMist[1]   = fc.sunRadiance[1];
        cb.sunRadAndMist[2]   = fc.sunRadiance[2];
        cb.sunRadAndMist[3]   = std::clamp(settings.valleyMistStrength, 0.0f, 2.5f);
        cb.skyZenithAndHum[0] = fc.skyZenith[0];
        cb.skyZenithAndHum[1] = fc.skyZenith[1];
        cb.skyZenithAndHum[2] = fc.skyZenith[2];
        cb.skyZenithAndHum[3] = std::clamp(baLive[24] * 0.5f, 0.0f, 1.0f);
        cb.lodClipParams[0]   = hasLodClip ? lodOutputs->clipOriginX : 0.0f;
        cb.lodClipParams[1]   = hasLodClip ? lodOutputs->clipOriginZ : 0.0f;
        cb.lodClipParams[2]   = hasLodClip ? lodOutputs->clipSizeBlocks : 4096.0f;
        cb.lodClipParams[3]   = hasLodClip ? 1.0f : 0.0f;
        cb.lodShadowParams[0] = hasLodShad ? lodOutputs->shadowRadiusBlocks : 1280.0f;
        cb.lodShadowParams[1] = hasLodShad ? 1.0f : 0.0f;
        cb.lodShadowParams[2] = std::clamp(baLive[10], 140.0f, 250.0f); // Exact lower cloud deck altitude Y for 3D cloud-vs-LOD depth test
        cb.lodShadowParams[3] = settings.sunsetWarmth;
    }

    const uint64_t cbOffset = static_cast<uint64_t>(slot) * kCbSlotBytes;
    std::memcpy(mMappedCb + cbOffset, &cb, sizeof(cb));
    const D3D12_GPU_VIRTUAL_ADDRESS cbGpuVa = mCbUpload->GetGPUVirtualAddress() + cbOffset;

    const D3D12_CPU_DESCRIPTOR_HANDLE cpuStart = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
    const D3D12_GPU_DESCRIPTOR_HANDLE gpuStart = mDescriptorHeap->GetGPUDescriptorHandleForHeapStart();
    auto cpuAt = [&](uint32_t sub, uint32_t idx) noexcept {
        D3D12_CPU_DESCRIPTOR_HANDLE h = cpuStart;
        h.ptr += static_cast<SIZE_T>(baseIndex + sub * kDescriptorsPerSub + idx) * mDescriptorSize;
        return h;
    };
    auto gpuAt = [&](uint32_t sub, uint32_t idx) noexcept {
        D3D12_GPU_DESCRIPTOR_HANDLE h = gpuStart;
        h.ptr += static_cast<UINT64>(baseIndex + sub * kDescriptorsPerSub + idx) * mDescriptorSize;
        return h;
    };

    const DXGI_FORMAT depthFmt = ResolveDepthSrvFmt(nativeRes.depthtex0->GetDesc().Format);
    ID3D12Resource* c0Res = bindPreFwdHdr ? mHdrTarget.Get() : (rawHdrColor0 ? rawHdrColor0 : mHdrTarget.Get());
    ID3D12Resource* c6Res = nativeRes.colortex6 ? nativeRes.colortex6 : mDummyTex.Get();
    ID3D12Resource* c7Res = nativeRes.colortex7 ? nativeRes.colortex7 : mDummyTex.Get();

    ID3D12DescriptorHeap* heaps[] = { mDescriptorHeap.Get() };
    cmdList->SetDescriptorHeaps(1u, heaps);
    cmdList->SetComputeRootSignature(mRootSignature.Get());
    cmdList->SetComputeRootConstantBufferView(0u, cbGpuVa);

    if (mBloomQtrA && mBloomEighth && mBloomQtrB && mDummyTex &&
        (mPrebakedBloomA != mBloomQtrA.Get() || mPrebakedW != mBloomQtrW || mPrebakedH != mBloomQtrH)) {
        mPrebakedBloomA = mBloomQtrA.Get(); mPrebakedW = mBloomQtrW; mPrebakedH = mBloomQtrH;
        const D3D12_CPU_DESCRIPTOR_HANDLE h0 = mDescriptorHeap->GetCPUDescriptorHandleForHeapStart();
        for (uint32_t sl = 0u; sl < kFrameSlots; ++sl) {
            auto at = [&](uint32_t sub, uint32_t idx) noexcept {
                D3D12_CPU_DESCRIPTOR_HANDLE h = h0;
                h.ptr += static_cast<SIZE_T>(sl * kDescriptorsPerSlot + sub * kDescriptorsPerSub + idx) * mDescriptorSize;
                return h;
            };
            for (uint32_t sub = 0u; sub <= 2u; ++sub) {
                for (uint32_t k = 0u; k < kSrvCountPerSub; ++k) CreateTexSRV(mDevice.Get(), mDummyTex.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, at(sub, k));
            }
            CreateTexUAV(mDevice.Get(), mBloomQtrA.Get(),   DXGI_FORMAT_R11G11B10_FLOAT, at(0u, kSrvCountPerSub));
            CreateTexSRV(mDevice.Get(), mBloomQtrA.Get(),   DXGI_FORMAT_R11G11B10_FLOAT, at(1u, 0u));
            CreateTexUAV(mDevice.Get(), mBloomEighth.Get(), DXGI_FORMAT_R11G11B10_FLOAT, at(1u, kSrvCountPerSub));
            CreateTexSRV(mDevice.Get(), mBloomEighth.Get(), DXGI_FORMAT_R11G11B10_FLOAT, at(2u, 0u));
            CreateTexSRV(mDevice.Get(), mBloomQtrA.Get(),   DXGI_FORMAT_R11G11B10_FLOAT, at(2u, 9u));
            CreateTexUAV(mDevice.Get(), mBloomQtrB.Get(),   DXGI_FORMAT_R11G11B10_FLOAT, at(2u, kSrvCountPerSub));
        }
    }
    // 3. 1/4-res Dual-Kawase Bloom Pyramid (only when bloom is enabled, strength > 0, and not in G-buffer debug view)
    const bool runBloom = settings.enableBloom && (cb.bloomQuality > 0u) && (cb.bloomStrength > 0.001f) && (cb.debugView <= 2u);
    if (runBloom) {
        // Sub-table 0: CSBloomPrefilter (srcHdrRes + c0Res + c1Res + c7Res + depth0 + handDepth -> mBloomQtrA)
        CreateTexSRV(mDevice.Get(), srcHdrRes,           srcHdrFmt,                      cpuAt(0u, 0u));
        CreateTexSRV(mDevice.Get(), c0Res,               DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(0u, 1u));
        CreateTexSRV(mDevice.Get(), nativeRes.colortex1, DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(0u, 2u));
        CreateTexSRV(mDevice.Get(), c7Res,               c7Res->GetDesc().Format,        cpuAt(0u, 7u));
        CreateTexSRV(mDevice.Get(), nativeRes.depthtex0, depthFmt,                       cpuAt(0u, 8u));
        CreateTexSRV(mDevice.Get(), handDepthInput ? handDepthInput : mDummyTex.Get(),
                     handDepthInput ? ResolveDepthSrvFmt(handDepthInput->GetDesc().Format) : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(0u, 11u));

        D3D12_RESOURCE_BARRIER bPre = MakeTransition(mBloomQtrA.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1u, &bPre);
        cmdList->SetPipelineState(mBloomPrefilterPSO.Get());
        cmdList->SetComputeRootDescriptorTable(1u, gpuAt(0u, 0u));
        cmdList->SetComputeRootDescriptorTable(2u, gpuAt(0u, kSrvCountPerSub));
        cmdList->Dispatch((mBloomQtrW + 7u) / 8u, (mBloomQtrH + 7u) / 8u, 1u);

        // Sub-table 1: CSBloomDownsample (pre-baked static descriptors)

        D3D12_RESOURCE_BARRIER bDown[2] = {
            MakeTransition(mBloomQtrA.Get(),   D3D12_RESOURCE_STATE_UNORDERED_ACCESS,         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(mBloomEighth.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        };
        cmdList->ResourceBarrier(2u, bDown);
        cmdList->SetPipelineState(mBloomDownsamplePSO.Get());
        cmdList->SetComputeRootDescriptorTable(1u, gpuAt(1u, 0u));
        cmdList->SetComputeRootDescriptorTable(2u, gpuAt(1u, kSrvCountPerSub));
        cmdList->Dispatch((mBloomEighthW + 7u) / 8u, (mBloomEighthH + 7u) / 8u, 1u);

        // Sub-table 2: CSBloomUpsample (pre-baked static descriptors)

        D3D12_RESOURCE_BARRIER bUp[2] = {
            MakeTransition(mBloomEighth.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            MakeTransition(mBloomQtrB.Get(),   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        };
        cmdList->ResourceBarrier(2u, bUp);
        cmdList->SetPipelineState(mBloomUpsamplePSO.Get());
        cmdList->SetComputeRootDescriptorTable(1u, gpuAt(2u, 0u));
        cmdList->SetComputeRootDescriptorTable(2u, gpuAt(2u, kSrvCountPerSub));
        cmdList->Dispatch((mBloomQtrW + 7u) / 8u, (mBloomQtrH + 7u) / 8u, 1u);

        D3D12_RESOURCE_BARRIER bDone = MakeTransition(mBloomQtrB.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1u, &bDone);
    }

    // 4. Sub-table 3: CSFinalPost (srcHdrRes + mBloomQtrB + G-buffers + LOD clipmaps -> nativeRes.colortex5)
    ID3D12Resource* specAlbRes = specAlbedoRes ? specAlbedoRes : nativeRes.colortex2;
    CreateTexSRV(mDevice.Get(), srcHdrRes,           srcHdrFmt,                      cpuAt(3u, 0u));
    CreateTexSRV(mDevice.Get(), c0Res,               DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(3u, 1u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex1, DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(3u, 2u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex2, DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(3u, 3u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex3, DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(3u, 4u));
    CreateTexSRV(mDevice.Get(), nativeRes.colortex4, DXGI_FORMAT_R16G16_FLOAT,       cpuAt(3u, 5u));
    CreateTexSRV(mDevice.Get(), c6Res,               c6Res->GetDesc().Format,        cpuAt(3u, 6u));
    CreateTexSRV(mDevice.Get(), c7Res,               c7Res->GetDesc().Format,        cpuAt(3u, 7u));
    CreateTexSRV(mDevice.Get(), nativeRes.depthtex0, depthFmt,                       cpuAt(3u, 8u));
    CreateTexSRV(mDevice.Get(), runBloom ? mBloomQtrB.Get() : mDummyTex.Get(),
                 runBloom ? DXGI_FORMAT_R11G11B10_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 9u));
    CreateTexSRV(mDevice.Get(), specAlbRes,          DXGI_FORMAT_R8G8B8A8_UNORM,     cpuAt(3u, 10u));
    CreateTexSRV(mDevice.Get(), handDepthInput ? handDepthInput : mDummyTex.Get(),
                 handDepthInput ? ResolveDepthSrvFmt(handDepthInput->GetDesc().Format) : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 11u));
    bool runPostAa = (settings.postAaMode > 0) && (cb.debugView == 0u) && (mPostAaPSO != nullptr);
    if (runPostAa && !mPostAaScratch) {
        runPostAa = CreateUavTex2D(mDevice.Get(), outW, outH, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, mPostAaScratch);
    }
    const bool bindSelSnap = (bindPreFwdHdr && mHasValidPreBlitSnap && mDeferredHdrSnap != nullptr);
    CreateTexSRV(mDevice.Get(), bindSelSnap ? mDeferredHdrSnap.Get() : mDummyTex.Get(), bindSelSnap ? DXGI_FORMAT_R11G11B10_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 12u));
    const bool hasNatGb = ((cb.flags & (1u << 22)) != 0u);
    CreateTexSRV(mDevice.Get(), hasNatGb ? nativeAlbedoInput : mDummyTex.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 13u));
    CreateTexSRV(mDevice.Get(), hasNatGb ? nativeDepthInput  : mDummyTex.Get(), hasNatGb ? ResolveDepthSrvFmt(nativeDepthInput->GetDesc().Format) : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 14u));
    CreateTexSRV(mDevice.Get(), hasLod ? lodOutputs->lodColor       : mDummyTex.Get(), hasLod ? lodOutputs->lodColor->GetDesc().Format       : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 15u));
    CreateTexSRV(mDevice.Get(), hasLod ? lodOutputs->lodLinearDepth : mDummyTex.Get(), hasLod ? lodOutputs->lodLinearDepth->GetDesc().Format : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 16u));
    CreateTexSRV(mDevice.Get(), hasLodClip ? lodOutputs->heightClipmapTex    : mDummyTex.Get(), hasLodClip ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 17u));
    CreateTexSRV(mDevice.Get(), hasLodShad ? lodOutputs->distantShadowMapTex : mDummyTex.Get(), hasLodShad ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(3u, 18u));
    mHasValidPreBlitSnap = false;
    ID3D12Resource* finalOutRes = runPostAa ? mPostAaScratch.Get() : nativeRes.colortex5;
    CreateTexUAV(mDevice.Get(), finalOutRes, finalOutRes->GetDesc().Format, cpuAt(3u, kSrvCountPerSub));

    cmdList->SetPipelineState(mStyleOverridePso ? mStyleOverridePso : mPipelineState.Get());
    cmdList->SetComputeRootDescriptorTable(1u, gpuAt(3u, 0u));
    cmdList->SetComputeRootDescriptorTable(2u, gpuAt(3u, kSrvCountPerSub));
    cmdList->Dispatch((outW + 7u) / 8u, (outH + 7u) / 8u, 1u);

    if (runPostAa) {
        D3D12_RESOURCE_BARRIER aaToSrv = MakeTransition(mPostAaScratch.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmdList->ResourceBarrier(1u, &aaToSrv);
        CreateTexSRV(mDevice.Get(), mPostAaScratch.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(4u, 0u));
        for (uint32_t k = 1u; k < kSrvCountPerSub; ++k) CreateTexSRV(mDevice.Get(), mDummyTex.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, cpuAt(4u, k));
        CreateTexSRV(mDevice.Get(), nativeRes.colortex3,  DXGI_FORMAT_R16G16B16A16_FLOAT, cpuAt(4u, 4u));
        CreateTexSRV(mDevice.Get(), nativeRes.depthtex0,  depthFmt,                       cpuAt(4u, 8u));
        if (handDepthInput != nullptr) {
            CreateTexSRV(mDevice.Get(), handDepthInput, ResolveDepthSrvFmt(handDepthInput->GetDesc().Format), cpuAt(4u, 11u));
        }
        if (hasNatGb) {
            CreateTexSRV(mDevice.Get(), nativeDepthInput, ResolveDepthSrvFmt(nativeDepthInput->GetDesc().Format), cpuAt(4u, 14u));
        }
        CreateTexUAV(mDevice.Get(), nativeRes.colortex5, nativeRes.colortex5->GetDesc().Format, cpuAt(4u, kSrvCountPerSub));
        cmdList->SetPipelineState(mPostAaPSO.Get());
        cmdList->SetComputeRootDescriptorTable(1u, gpuAt(4u, 0u));
        cmdList->SetComputeRootDescriptorTable(2u, gpuAt(4u, kSrvCountPerSub));
        cmdList->Dispatch((outW + 7u) / 8u, (outH + 7u) / 8u, 1u);
        D3D12_RESOURCE_BARRIER aaToUav = MakeTransition(mPostAaScratch.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmdList->ResourceBarrier(1u, &aaToUav);
    }

    // 5. Restore mHdrTarget -> UNORDERED_ACCESS for next frame's DLSS-RR + CSTranslucent
    if (externalHdrInput == nullptr || bindPreFwdHdr) {
        D3D12_RESOURCE_BARRIER bRestore = MakeTransition(
            mHdrTarget.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS
        );
        cmdList->ResourceBarrier(1u, &bRestore);
    }
}

} // namespace vibrantpt::dxr