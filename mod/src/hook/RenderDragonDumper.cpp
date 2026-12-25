#include "hook/RenderDragonDumper.h"
#include "core/LogDir.h"

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <d3dcommon.h>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace vibrantpt::hook {

namespace {

const char* GetTriggerPath() noexcept {
    static const std::string p = [] {
        char tmp[MAX_PATH]{};
        vibrantpt::core::GetLogDirA(MAX_PATH, tmp);
        return std::string(tmp) + "vibrantpt_trigger_rd_dump.txt";
    }();
    return p.c_str();
}

const char* GetDumpLogPath() noexcept {
    static const std::string p = [] {
        char tmp[MAX_PATH]{};
        vibrantpt::core::GetLogDirA(MAX_PATH, tmp);
        return std::string(tmp) + "vibrantpt_rd_dump.log";
    }();
    return p.c_str();
}

std::string QueryDebugName(ID3D12Resource* res) noexcept {
    if (res == nullptr) return {};
    char bufA[256]{};
    UINT szA = sizeof(bufA) - 1u;
    if (SUCCEEDED(res->GetPrivateData(WKPDID_D3DDebugObjectName, &szA, bufA)) && szA > 0u) {
        bufA[sizeof(bufA) - 1u] = '\0';
        return std::string(bufA);
    }
    wchar_t bufW[256]{};
    UINT    szW = sizeof(bufW) - sizeof(wchar_t);
    if (SUCCEEDED(res->GetPrivateData(WKPDID_D3DDebugObjectNameW, &szW, bufW)) && szW >= sizeof(wchar_t)) {
        bufW[255] = L'\0';
        char utf8[512]{};
        const int n = WideCharToMultiByte(CP_UTF8, 0, bufW, -1, utf8, sizeof(utf8), nullptr, nullptr);
        if (n > 1) return std::string(utf8);
    }
    return {};
}

std::string FormatResourceState(D3D12_RESOURCE_STATES s) {
    if (s == D3D12_RESOURCE_STATE_COMMON) return "COMMON";
    std::string out;
    auto add = [&](D3D12_RESOURCE_STATES bit, const char* name) {
        if ((s & bit) == bit) {
            if (!out.empty()) out += "|";
            out += name;
        }
    };
    add(D3D12_RESOURCE_STATE_RENDER_TARGET, "RT");
    add(D3D12_RESOURCE_STATE_UNORDERED_ACCESS, "UAV");
    add(D3D12_RESOURCE_STATE_DEPTH_WRITE, "DEPTH_W");
    add(D3D12_RESOURCE_STATE_DEPTH_READ, "DEPTH_R");
    add(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, "NON_PS_SRV");
    add(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, "PS_SRV");
    add(D3D12_RESOURCE_STATE_COPY_DEST, "COPY_DST");
    add(D3D12_RESOURCE_STATE_COPY_SOURCE, "COPY_SRC");
    if (out.empty()) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "0x%X", static_cast<unsigned>(s));
        return std::string(buf);
    }
    return out;
}

bool IsSupportedProbeColorFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return true;
    default:
        return false;
    }
}

uint32_t BytesPerPixelForProbeFormat(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
        return 8u;
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        return 4u;
    case DXGI_FORMAT_R16_FLOAT:
        return 2u;
    default:
        return 0u;
    }
}

float HalfToFloat(uint16_t h) noexcept {
    const uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16u;
    const uint32_t exp  = (static_cast<uint32_t>(h) & 0x7C00u) >> 10u;
    const uint32_t mant = (static_cast<uint32_t>(h) & 0x03FFu);
    uint32_t bits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = sign;
        } else {
            uint32_t m = mant;
            uint32_t e = 127u - 15u + 1u;
            while ((m & 0x0400u) == 0u) {
                m <<= 1u;
                --e;
            }
            m &= 0x03FFu;
            bits = sign | (e << 23u) | (m << 13u);
        }
    } else if (exp == 31u) {
        bits = sign | 0x7F800000u | (mant << 13u);
    } else {
        bits = sign | ((exp + (127u - 15u)) << 23u) | (mant << 13u);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

float DecodeFloatBits(uint32_t expBits, uint32_t mantBits, uint32_t raw) noexcept {
    const uint32_t mantMask = (1u << mantBits) - 1u;
    const uint32_t expMask  = (1u << expBits) - 1u;
    const uint32_t exp      = (raw >> mantBits) & expMask;
    const uint32_t mant     = raw & mantMask;
    uint32_t bits = 0u;
    if (exp == 0u) {
        if (mant == 0u) {
            bits = 0u;
        } else {
            uint32_t m = mant;
            uint32_t e = 127u - 15u + 1u;
            const uint32_t implicitBit = 1u << mantBits;
            while ((m & implicitBit) == 0u) {
                m <<= 1u;
                --e;
            }
            m &= mantMask;
            bits = (e << 23u) | (m << (23u - mantBits));
        }
    } else if (exp == expMask) {
        bits = 0x7F800000u | (mant << (23u - mantBits));
    } else {
        bits = ((exp + (127u - 15u)) << 23u) | (mant << (23u - mantBits));
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

void DecodeR11G11B10(uint32_t packed, float out[3]) noexcept {
    out[0] = DecodeFloatBits(5u, 6u, packed & 0x7FFu);
    out[1] = DecodeFloatBits(5u, 6u, (packed >> 11u) & 0x7FFu);
    out[2] = DecodeFloatBits(5u, 5u, (packed >> 22u) & 0x3FFu);
}

std::string DecodeProbePoint(DXGI_FORMAT fmt, const uint8_t* basePtr) {
    const uint32_t bpp = BytesPerPixelForProbeFormat(fmt);
    if (bpp == 0u || basePtr == nullptr) return "unsupported";

    // 4 pixels of 2x2 box: (0,0), (1,0), (0,1), (1,1) with RowPitch = 256
    const uint8_t* p00 = basePtr;
    const uint8_t* p10 = basePtr + bpp;
    const uint8_t* p01 = basePtr + 256u;
    const uint8_t* p11 = basePtr + 256u + bpp;
    const uint8_t* pts[4] = { p00, p10, p01, p11 };

    char buf[512]{};
    switch (fmt) {
    case DXGI_FORMAT_R16G16B16A16_UINT: {
        uint16_t v[4]{};
        std::memcpy(v, p00, 8u);
        float avgU[4]{};
        for (int k = 0; k < 4; ++k) {
            uint16_t vk[4]{};
            std::memcpy(vk, pts[k], 8u);
            for (int c = 0; c < 4; ++c) avgU[c] += static_cast<float>(vk[c]) * 0.25f;
        }
        std::snprintf(
            buf, sizeof(buf),
            "hex=[%04X %04X %04X %04X] u16=[%u %u %u %u] unorm16=[%.4f %.4f %.4f %.4f] "
            "bytes_lo_hi=[(lo=%u/%.3f,hi=%u/%.3f) (lo=%u/%.3f,hi=%u/%.3f) (lo=%u/%.3f,hi=%u/%.3f) (lo=%u/%.3f,hi=%u/%.3f)] "
            "f16_cast=[%.4f %.4f %.4f %.4f] avg2x2_u16=[%.1f %.1f %.1f %.1f]",
            v[0], v[1], v[2], v[3],
            v[0], v[1], v[2], v[3],
            v[0] / 65535.0f, v[1] / 65535.0f, v[2] / 65535.0f, v[3] / 65535.0f,
            v[0] & 0xFFu, (v[0] & 0xFFu) / 255.0f, v[0] >> 8u, (v[0] >> 8u) / 255.0f,
            v[1] & 0xFFu, (v[1] & 0xFFu) / 255.0f, v[1] >> 8u, (v[1] >> 8u) / 255.0f,
            v[2] & 0xFFu, (v[2] & 0xFFu) / 255.0f, v[2] >> 8u, (v[2] >> 8u) / 255.0f,
            v[3] & 0xFFu, (v[3] & 0xFFu) / 255.0f, v[3] >> 8u, (v[3] >> 8u) / 255.0f,
            HalfToFloat(v[0]), HalfToFloat(v[1]), HalfToFloat(v[2]), HalfToFloat(v[3]),
            avgU[0], avgU[1], avgU[2], avgU[3]
        );
        return std::string(buf);
    }
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: {
        float avg[4]{};
        for (int k = 0; k < 4; ++k) {
            for (int c = 0; c < 4; ++c) avg[c] += (pts[k][c] / 255.0f) * 0.25f;
        }
        std::snprintf(
            buf, sizeof(buf),
            "hex=[%02X %02X %02X %02X] unorm=[%.4f %.4f %.4f %.4f] avg2x2=[%.4f %.4f %.4f %.4f]",
            p00[0], p00[1], p00[2], p00[3],
            p00[0] / 255.0f, p00[1] / 255.0f, p00[2] / 255.0f, p00[3] / 255.0f,
            avg[0], avg[1], avg[2], avg[3]
        );
        return std::string(buf);
    }
    case DXGI_FORMAT_R16G16B16A16_FLOAT: {
        uint16_t v[4]{};
        std::memcpy(v, p00, 8u);
        float f[4]{ HalfToFloat(v[0]), HalfToFloat(v[1]), HalfToFloat(v[2]), HalfToFloat(v[3]) };
        float avg[4]{};
        for (int k = 0; k < 4; ++k) {
            uint16_t vk[4]{};
            std::memcpy(vk, pts[k], 8u);
            for (int c = 0; c < 4; ++c) avg[c] += HalfToFloat(vk[c]) * 0.25f;
        }
        std::snprintf(
            buf, sizeof(buf),
            "fp16=[%.5f %.5f %.5f %.5f] avg2x2=[%.5f %.5f %.5f %.5f]",
            f[0], f[1], f[2], f[3], avg[0], avg[1], avg[2], avg[3]
        );
        return std::string(buf);
    }
    case DXGI_FORMAT_R16G16B16A16_UNORM: {
        uint16_t v[4]{};
        std::memcpy(v, p00, 8u);
        float avg[4]{};
        for (int k = 0; k < 4; ++k) {
            uint16_t vk[4]{};
            std::memcpy(vk, pts[k], 8u);
            for (int c = 0; c < 4; ++c) avg[c] += (vk[c] / 65535.0f) * 0.25f;
        }
        std::snprintf(
            buf, sizeof(buf),
            "unorm16=[%.5f %.5f %.5f %.5f] avg2x2=[%.5f %.5f %.5f %.5f]",
            v[0] / 65535.0f, v[1] / 65535.0f, v[2] / 65535.0f, v[3] / 65535.0f,
            avg[0], avg[1], avg[2], avg[3]
        );
        return std::string(buf);
    }
    case DXGI_FORMAT_R16G16B16A16_SNORM: {
        int16_t v[4]{};
        std::memcpy(v, p00, 8u);
        float avg[4]{};
        for (int k = 0; k < 4; ++k) {
            int16_t vk[4]{};
            std::memcpy(vk, pts[k], 8u);
            for (int c = 0; c < 4; ++c) avg[c] += std::max(-1.0f, vk[c] / 32767.0f) * 0.25f;
        }
        std::snprintf(
            buf, sizeof(buf),
            "snorm16=[%.5f %.5f %.5f %.5f] avg2x2=[%.5f %.5f %.5f %.5f]",
            std::max(-1.0f, v[0] / 32767.0f), std::max(-1.0f, v[1] / 32767.0f),
            std::max(-1.0f, v[2] / 32767.0f), std::max(-1.0f, v[3] / 32767.0f),
            avg[0], avg[1], avg[2], avg[3]
        );
        return std::string(buf);
    }
    case DXGI_FORMAT_R16G16_FLOAT: {
        uint16_t v[2]{};
        std::memcpy(v, p00, 4u);
        float avg[2]{};
        for (int k = 0; k < 4; ++k) {
            uint16_t vk[2]{};
            std::memcpy(vk, pts[k], 4u);
            avg[0] += HalfToFloat(vk[0]) * 0.25f;
            avg[1] += HalfToFloat(vk[1]) * 0.25f;
        }
        std::snprintf(
            buf, sizeof(buf),
            "fp16x2=[%.5f %.5f] avg2x2=[%.5f %.5f]",
            HalfToFloat(v[0]), HalfToFloat(v[1]), avg[0], avg[1]
        );
        return std::string(buf);
    }
    case DXGI_FORMAT_R16_FLOAT: {
        uint16_t v = 0u;
        std::memcpy(&v, p00, 2u);
        float avg = 0.0f;
        for (int k = 0; k < 4; ++k) {
            uint16_t vk = 0u;
            std::memcpy(&vk, pts[k], 2u);
            avg += HalfToFloat(vk) * 0.25f;
        }
        std::snprintf(buf, sizeof(buf), "f=%.6f avg2x2=%.6f", HalfToFloat(v), avg);
        return std::string(buf);
    }
    case DXGI_FORMAT_R32_FLOAT: {
        float    f   = 0.0f;
        uint32_t raw = 0u;
        std::memcpy(&f, p00, 4u);
        std::memcpy(&raw, p00, 4u);
        float avg = 0.0f;
        for (int k = 0; k < 4; ++k) {
            float fk = 0.0f;
            std::memcpy(&fk, pts[k], 4u);
            avg += fk * 0.25f;
        }
        std::snprintf(buf, sizeof(buf), "f=%.6f (0x%08X) avg2x2=%.6f", f, raw, avg);
        return std::string(buf);
    }
    case DXGI_FORMAT_R11G11B10_FLOAT: {
        uint32_t packed = 0u;
        std::memcpy(&packed, p00, 4u);
        float rgb[3]{};
        DecodeR11G11B10(packed, rgb);
        float avg[3]{};
        for (int k = 0; k < 4; ++k) {
            uint32_t pk = 0u;
            std::memcpy(&pk, pts[k], 4u);
            float rk[3]{};
            DecodeR11G11B10(pk, rk);
            for (int c = 0; c < 3; ++c) avg[c] += rk[c] * 0.25f;
        }
        std::snprintf(
            buf, sizeof(buf),
            "r11g11b10=[%.5f %.5f %.5f] avg2x2=[%.5f %.5f %.5f]",
            rgb[0], rgb[1], rgb[2], avg[0], avg[1], avg[2]
        );
        return std::string(buf);
    }
    case DXGI_FORMAT_R10G10B10A2_UNORM: {
        uint32_t pk = 0u;
        std::memcpy(&pk, p00, 4u);
        const float r = (pk & 0x3FFu) / 1023.0f;
        const float g = ((pk >> 10u) & 0x3FFu) / 1023.0f;
        const float b = ((pk >> 20u) & 0x3FFu) / 1023.0f;
        const float a = ((pk >> 30u) & 0x3u) / 3.0f;
        std::snprintf(buf, sizeof(buf), "r10g10b10a2=[%.4f %.4f %.4f %.2f]", r, g, b, a);
        return std::string(buf);
    }
    default:
        return "unsupported";
    }
}

} // namespace

RenderDragonDumper& RenderDragonDumper::Instance() noexcept {
    static RenderDragonDumper inst;
    return inst;
}

void RenderDragonDumper::InitializeOnce() noexcept {
    if (mInitialized.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
#if defined(VIBRANTPT_STANDALONE)
    mDisableLegacyPathEnv = true;
#endif
    if (const char* v = std::getenv("VIBRANTPT_DISABLE_LEGACY_PATH"); v != nullptr && v[0] == '1') {
        mDisableLegacyPathEnv = true;
    }
    if (const char* v = std::getenv("VIBRANTPT_FRONTEND"); v != nullptr && std::strcmp(v, "renderdragon") == 0) {
        mDisableLegacyPathEnv = true;
    }
    if (const char* v = std::getenv("VIBRANTPT_RD_DUMP"); v != nullptr && v[0] == '1') {
        mAutoDumpEnv = true;
    }
    // S-12: AppContainer trigger-file polling is disabled by default; requires explicit debug toggle.
    if (const char* v = std::getenv("VIBRANTPT_ENABLE_RD_DUMP_POLL"); v != nullptr && v[0] == '1') {
        mEnableTriggerFilePoll = true;
    }
}

void RenderDragonDumper::Shutdown() noexcept {
    mRecording.store(false, std::memory_order_release);
    mArmedOrRecording.store(false, std::memory_order_release);
    mPendingReadbackFrame = 0u;
    std::lock_guard<std::mutex> lock(mMutex);
    mReadbackBuf.Reset();
    mEvents.clear();
    mProbes.clear();
    mProbeCountPerRes.clear();
    mPsoCounters.clear();
    mReferencedInFrame.clear();
}

bool RenderDragonDumper::EnsureReadbackBuffer(ID3D12Device* device) noexcept {
    if (mReadbackBuf != nullptr) return true;
    if (device == nullptr) return false;

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width            = kReadbackBufBytes;
    rd.Height           = 1u;
    rd.DepthOrArraySize = 1u;
    rd.MipLevels        = 1u;
    rd.Format           = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1u;
    rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    return SUCCEEDED(device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&mReadbackBuf)
    ));
}

const char* RenderDragonDumper::DxgiFormatName(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_UNKNOWN:                return "UNKNOWN";
    case DXGI_FORMAT_R8G8B8A8_UNORM:         return "R8G8B8A8_UNORM";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:    return "R8G8B8A8_UNORM_SRGB";
    case DXGI_FORMAT_B8G8R8A8_UNORM:         return "B8G8R8A8_UNORM";
    case DXGI_FORMAT_R10G10B10A2_UNORM:      return "R10G10B10A2_UNORM";
    case DXGI_FORMAT_R10G10B10A2_UINT:       return "R10G10B10A2_UINT";
    case DXGI_FORMAT_R11G11B10_FLOAT:        return "R11G11B10_FLOAT";
    case DXGI_FORMAT_R16G16_FLOAT:           return "R16G16_FLOAT";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:     return "R16G16B16A16_FLOAT";
    case DXGI_FORMAT_R16G16B16A16_UNORM:     return "R16G16B16A16_UNORM";
    case DXGI_FORMAT_R16G16B16A16_UINT:      return "R16G16B16A16_UINT";
    case DXGI_FORMAT_R16G16B16A16_SNORM:     return "R16G16B16A16_SNORM";
    case DXGI_FORMAT_R16G16B16A16_SINT:      return "R16G16B16A16_SINT";
    case DXGI_FORMAT_R8G8_UNORM:             return "R8G8_UNORM";
    case DXGI_FORMAT_R8G8_SNORM:             return "R8G8_SNORM";
    case DXGI_FORMAT_R8_UNORM:               return "R8_UNORM";
    case DXGI_FORMAT_R16_TYPELESS:           return "R16_TYPELESS";
    case DXGI_FORMAT_D16_UNORM:              return "D16_UNORM";
    case DXGI_FORMAT_R16_UNORM:              return "R16_UNORM";
    case DXGI_FORMAT_R16_FLOAT:              return "R16_FLOAT";
    case DXGI_FORMAT_R32_FLOAT:              return "R32_FLOAT";
    case DXGI_FORMAT_D32_FLOAT:              return "D32_FLOAT";
    case DXGI_FORMAT_R32_TYPELESS:           return "R32_TYPELESS";
    case DXGI_FORMAT_D24_UNORM_S8_UINT:      return "D24_UNORM_S8_UINT";
    case DXGI_FORMAT_R24G8_TYPELESS:         return "R24G8_TYPELESS";
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:   return "D32_FLOAT_S8X24_UINT";
    case DXGI_FORMAT_R32G8X24_TYPELESS:      return "R32G8X24_TYPELESS";
    default: {
        static thread_local char buf[24];
        std::snprintf(buf, sizeof(buf), "FMT_%u", static_cast<unsigned>(fmt));
        return buf;
    }
    }
}

void RenderDragonDumper::OnPresent(
    ID3D12Device* device,
    uint32_t      frameIdx,
    uint32_t      swapW,
    uint32_t      swapH,
    DXGI_FORMAT   swapFmt
) noexcept {
    InitializeOnce();

    if (mPendingReadbackFrame != 0u && frameIdx >= mPendingReadbackFrame) {
        mPendingReadbackFrame = 0u;
        FlushLog();
        mArmedOrRecording.store(false, std::memory_order_release);
        return;
    }

    if (mRecording.load(std::memory_order_acquire)) {
        mRecording.store(false, std::memory_order_release);
        mCaptureFrameIdx      = frameIdx;
        mCaptureSwapW         = swapW;
        mCaptureSwapH         = swapH;
        mCaptureSwapFmt       = swapFmt;
        mPendingReadbackFrame = frameIdx + 4u;
        return;
    }

    if (mPendingReadbackFrame != 0u) {
        return;
    }

    bool shouldArm = false;
    if (mManualRequest.exchange(false, std::memory_order_acq_rel)) {
        shouldArm = true;
    } else if (mAutoDumpEnv && !mAutoDumpFired && frameIdx >= 120u) {
        mAutoDumpFired = true;
        shouldArm      = true;
    } else if (mEnableTriggerFilePoll && (frameIdx % 30u) == 0u) {
        std::error_code ec;
        if (std::filesystem::exists(GetTriggerPath(), ec)) {
            std::filesystem::remove(GetTriggerPath(), ec);
            shouldArm = true;
        }
    }

    if (shouldArm) {
        std::lock_guard<std::mutex> lock(mMutex);
        EnsureReadbackBuffer(device);
        mCaptureSwapW = swapW;
        mCaptureSwapH = swapH;
        mCaptureSwapFmt = swapFmt;
        mPsoCounters.clear();
        mProbeCountPerRes.clear();
        mEvents.clear();
        mProbes.clear();
        mReferencedInFrame.clear();
        mCurPso.clear();
        mCmdSummaries.clear();
        mArmedOrRecording.store(true, std::memory_order_release);
        mRecording.store(true, std::memory_order_release);
    }
}

void RenderDragonDumper::TrackTexture2D(
    ID3D12Resource*            res,
    const D3D12_RESOURCE_DESC& desc,
    D3D12_RESOURCE_STATES      initialState
) noexcept {
    if (res == nullptr || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
        return;
    }
    if (desc.Width < 320ull || desc.Height < 180u) {
        return;
    }
    std::lock_guard<std::mutex> lock(mMutex);
    auto it = mTextures.find(res);
    if (it == mTextures.end() && mTextures.size() >= 4096u) {
        return;
    }
    TrackedTex t{};
    t.ptr          = res;
    t.width        = desc.Width;
    t.height       = desc.Height;
    t.format       = desc.Format;
    t.flags        = desc.Flags;
    t.mipLevels    = desc.MipLevels;
    t.arraySize    = desc.DepthOrArraySize;
    t.initialState = initialState;
    t.seqId        = (it != mTextures.end()) ? it->second.seqId : mNextSeqId++;
    mTextures[res] = t;
}

void RenderDragonDumper::TrackRTV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res, DXGI_FORMAT viewFmt) noexcept {
    if (res == nullptr || handle.ptr == 0u) return;
    std::lock_guard<std::mutex> lock(mMutex);
    mRtvViews[handle.ptr] = ViewInfo{ res, viewFmt };
}

void RenderDragonDumper::TrackDSV(D3D12_CPU_DESCRIPTOR_HANDLE handle, ID3D12Resource* res, DXGI_FORMAT viewFmt) noexcept {
    if (res == nullptr || handle.ptr == 0u) return;
    std::lock_guard<std::mutex> lock(mMutex);
    mDsvViews[handle.ptr] = ViewInfo{ res, viewFmt };
}

void RenderDragonDumper::RequestDump() noexcept {
    mManualRequest.store(true, std::memory_order_release);
}

static std::string ExtractDxbcDigestHex(const void* bc, size_t len) {
    if (bc == nullptr || len < 32u) return {};
    const auto* b = static_cast<const uint8_t*>(bc);
    if (b[0] != 0x44u || b[1] != 0x58u || b[2] != 0x42u || b[3] != 0x43u) return {};
    char hex[33]{};
    static constexpr char kH[] = "0123456789ABCDEF";
    for (int i = 0; i < 16; ++i) { hex[i * 2] = kH[(b[4 + i] >> 4u) & 0xFu]; hex[i * 2 + 1] = kH[b[4 + i] & 0xFu]; }
    return std::string(hex, 32u);
}

void RenderDragonDumper::TrackGraphicsPso(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso) noexcept {
    if (desc == nullptr || pso == nullptr) return;
    PsoMeta pm{};
    pm.isCompute = false;
    pm.numRtvs   = desc->NumRenderTargets;
    pm.rtv0      = (desc->NumRenderTargets > 0u) ? desc->RTVFormats[0] : DXGI_FORMAT_UNKNOWN;
    pm.dsv       = desc->DSVFormat;
    pm.vsDig     = ExtractDxbcDigestHex(desc->VS.pShaderBytecode, desc->VS.BytecodeLength);
    pm.psDig     = ExtractDxbcDigestHex(desc->PS.pShaderBytecode, desc->PS.BytecodeLength);
    std::lock_guard<std::mutex> lock(mMutex);
    mPsoMeta[pso] = std::move(pm);
}

void RenderDragonDumper::TrackComputePso(const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc, ID3D12PipelineState* pso) noexcept {
    if (desc == nullptr || pso == nullptr) return;
    PsoMeta pm{}; pm.isCompute = true;
    pm.csDig = ExtractDxbcDigestHex(desc->CS.pShaderBytecode, desc->CS.BytecodeLength);
    std::lock_guard<std::mutex> lock(mMutex); mPsoMeta[pso] = std::move(pm);
}
struct DumperSubobjLayout {
    size_t innerOff  = 0u;
    size_t innerSize = 0u;
    size_t stride    = 0u;
};
template <typename T>
constexpr DumperSubobjLayout MakeDumperSubobjLayout() noexcept {
    struct alignas(void*) StreamSubobjProbe {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type;
        T                                   inner;
    };
    return DumperSubobjLayout{
        offsetof(StreamSubobjProbe, inner),
        sizeof(T),
        sizeof(StreamSubobjProbe)
    };
}
static DumperSubobjLayout GetDumperSubobjLayout(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE st) noexcept {
    switch (st) {
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:        return MakeDumperSubobjLayout<ID3D12RootSignature*>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:                    return MakeDumperSubobjLayout<D3D12_SHADER_BYTECODE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:         return MakeDumperSubobjLayout<D3D12_STREAM_OUTPUT_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:                 return MakeDumperSubobjLayout<D3D12_BLEND_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:             return MakeDumperSubobjLayout<UINT>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:            return MakeDumperSubobjLayout<D3D12_RASTERIZER_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1:           return MakeDumperSubobjLayout<D3D12_RASTERIZER_DESC1>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2:           return MakeDumperSubobjLayout<D3D12_RASTERIZER_DESC2>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:         return MakeDumperSubobjLayout<D3D12_DEPTH_STENCIL_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:        return MakeDumperSubobjLayout<D3D12_DEPTH_STENCIL_DESC1>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2:        return MakeDumperSubobjLayout<D3D12_DEPTH_STENCIL_DESC2>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:          return MakeDumperSubobjLayout<D3D12_INPUT_LAYOUT_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:    return MakeDumperSubobjLayout<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:    return MakeDumperSubobjLayout<D3D12_PRIMITIVE_TOPOLOGY_TYPE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: return MakeDumperSubobjLayout<D3D12_RT_FORMAT_ARRAY>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:  return MakeDumperSubobjLayout<DXGI_FORMAT>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:           return MakeDumperSubobjLayout<DXGI_SAMPLE_DESC>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:            return MakeDumperSubobjLayout<D3D12_CACHED_PIPELINE_STATE>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:                 return MakeDumperSubobjLayout<D3D12_PIPELINE_STATE_FLAGS>();
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:       return MakeDumperSubobjLayout<D3D12_VIEW_INSTANCING_DESC>();
    default: return {};
    }
}
void RenderDragonDumper::TrackPipelineStateStream(const D3D12_PIPELINE_STATE_STREAM_DESC* desc, ID3D12PipelineState* pso) noexcept {
    if (desc == nullptr || desc->pPipelineStateSubobjectStream == nullptr || desc->SizeInBytes < 8u || pso == nullptr) return;
    PsoMeta pm{};
    const auto* cur = static_cast<const uint8_t*>(desc->pPipelineStateSubobjectStream);
    const auto* end = cur + desc->SizeInBytes;
    while (cur + sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE) <= end) {
        D3D12_PIPELINE_STATE_SUBOBJECT_TYPE st{}; std::memcpy(&st, cur, sizeof(st));
        const DumperSubobjLayout lay = GetDumperSubobjLayout(st);
        if (lay.stride == 0u || cur + lay.innerOff + lay.innerSize > end) break;
        const uint8_t* pay = cur + lay.innerOff;
        if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS) { D3D12_SHADER_BYTECODE sb{}; std::memcpy(&sb, pay, lay.innerSize); pm.vsDig = ExtractDxbcDigestHex(sb.pShaderBytecode, sb.BytecodeLength); }
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS) { D3D12_SHADER_BYTECODE sb{}; std::memcpy(&sb, pay, lay.innerSize); pm.psDig = ExtractDxbcDigestHex(sb.pShaderBytecode, sb.BytecodeLength); }
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS) { D3D12_SHADER_BYTECODE sb{}; std::memcpy(&sb, pay, lay.innerSize); pm.isCompute = true; pm.csDig = ExtractDxbcDigestHex(sb.pShaderBytecode, sb.BytecodeLength); }
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS) { D3D12_RT_FORMAT_ARRAY r{}; std::memcpy(&r, pay, lay.innerSize); pm.numRtvs = r.NumRenderTargets; pm.rtv0 = (r.NumRenderTargets > 0u) ? r.RTFormats[0] : DXGI_FORMAT_UNKNOWN; }
        else if (st == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT) { std::memcpy(&pm.dsv, pay, lay.innerSize); }
        cur += lay.stride;
    }
    std::lock_guard<std::mutex> lock(mMutex); mPsoMeta[pso] = std::move(pm);
}

void RenderDragonDumper::RecordSetPipelineState(ID3D12GraphicsCommandList* cmdList, ID3D12PipelineState* pso) noexcept {
    if (!IsRecording() || cmdList == nullptr) return;
    std::lock_guard<std::mutex> lock(mMutex);
    ++mPsoCounters[cmdList];
    mCurPso[cmdList] = pso;
    if (pso != nullptr) {
        auto& v = mCmdSummaries[cmdList].psos;
        if (v.size() < 24u && std::find(v.begin(), v.end(), pso) == v.end()) v.push_back(pso);
    }
}

void RenderDragonDumper::RecordDraw(ID3D12GraphicsCommandList* cmdList, bool skipped) noexcept {
    if (!IsRecording() || cmdList == nullptr) return;
    std::lock_guard<std::mutex> lock(mMutex);
    auto& cs = mCmdSummaries[cmdList];
    if (skipped) ++cs.skippedDraws; else ++cs.draws;
}

void RenderDragonDumper::RecordDispatch(ID3D12GraphicsCommandList* cmdList, UINT gx, UINT gy, UINT gz, bool skipped) noexcept {
    if (!IsRecording() || cmdList == nullptr) return;
    std::lock_guard<std::mutex> lock(mMutex);
    auto& cs = mCmdSummaries[cmdList];
    if (skipped) ++cs.skippedDispatches; else ++cs.dispatches;
    PassEvent ev{};
    ev.kind     = EventKind::Dispatch;
    ev.cmdList  = cmdList;
    ev.psoSince = mPsoCounters[cmdList];
    mPsoCounters[cmdList] = 0u;
    ev.gx       = gx;
    ev.gy       = gy;
    ev.gz       = gz;
    mEvents.push_back(std::move(ev));
}

void RenderDragonDumper::RecordOMSetRenderTargets(
    ID3D12GraphicsCommandList*         cmdList,
    UINT                               numRTVs,
    const D3D12_CPU_DESCRIPTOR_HANDLE* rtvs,
    BOOL                               singleRange,
    UINT                               rtvIncSize,
    const D3D12_CPU_DESCRIPTOR_HANDLE* dsv
) noexcept {
    if (!IsRecording() || cmdList == nullptr) return;
    std::lock_guard<std::mutex> lock(mMutex);
    PassEvent ev{};
    ev.kind     = EventKind::OmSetRt;
    ev.cmdList  = cmdList;
    ev.psoSince = mPsoCounters[cmdList];
    mPsoCounters[cmdList] = 0u;
    ev.numRTVs  = (numRTVs < 8u) ? numRTVs : 8u;
    if (rtvs != nullptr) {
        for (UINT i = 0u; i < ev.numRTVs; ++i) {
            D3D12_CPU_DESCRIPTOR_HANDLE h = singleRange
                ? D3D12_CPU_DESCRIPTOR_HANDLE{ rtvs[0].ptr + static_cast<SIZE_T>(i) * rtvIncSize }
                : rtvs[i];
            auto it = mRtvViews.find(h.ptr);
            if (it != mRtvViews.end()) {
                ev.rtvs[i].res     = it->second.res;
                ev.rtvs[i].viewFmt = it->second.viewFmt;
                if (it->second.res != nullptr && mTextures.find(it->second.res) != mTextures.end()) {
                    mReferencedInFrame.insert(it->second.res);
                }
            }
        }
    }
    if (dsv != nullptr) {
        auto dit = mDsvViews.find(dsv->ptr);
        if (dit != mDsvViews.end()) {
            ev.dsv.res     = dit->second.res;
            ev.dsv.viewFmt = dit->second.viewFmt;
            if (dit->second.res != nullptr && mTextures.find(dit->second.res) != mTextures.end()) {
                mReferencedInFrame.insert(dit->second.res);
            }
        }
    }
    mEvents.push_back(std::move(ev));
}

void RenderDragonDumper::RecordResourceBarrier(
    ID3D12GraphicsCommandList*    cmdList,
    UINT                          numBarriers,
    const D3D12_RESOURCE_BARRIER* barriers
) noexcept {
    if (!IsRecording() || cmdList == nullptr || barriers == nullptr || numBarriers == 0u) return;
    std::lock_guard<std::mutex> lock(mMutex);
    auto ensureTrackedLocked = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES initHint) -> bool {
        if (res == nullptr) return false;
        if (mTextures.find(res) != mTextures.end()) return true;
        if (mTextures.size() >= 4096u) return false;
        const D3D12_RESOURCE_DESC d = res->GetDesc();
        if (d.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || d.Width < 320ull || d.Height < 180u) {
            return false;
        }
        TrackedTex t{};
        t.ptr          = res;
        t.width        = d.Width;
        t.height       = d.Height;
        t.format       = d.Format;
        t.flags        = d.Flags;
        t.mipLevels    = d.MipLevels;
        t.arraySize    = d.DepthOrArraySize;
        t.initialState = initHint;
        t.seqId        = mNextSeqId++;
        mTextures[res] = t;
        return true;
    };

    for (UINT i = 0u; i < numBarriers; ++i) {
        if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
            ID3D12Resource* res = barriers[i].Transition.pResource;
            if (!ensureTrackedLocked(res, barriers[i].Transition.StateBefore)) continue;
            mReferencedInFrame.insert(res);
            PassEvent ev{};
            ev.kind        = EventKind::BarrierTransition;
            ev.cmdList     = cmdList;
            ev.barrierRes  = res;
            ev.stateBefore = barriers[i].Transition.StateBefore;
            ev.stateAfter  = barriers[i].Transition.StateAfter;
            mEvents.push_back(std::move(ev));
        } else if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_UAV) {
            ID3D12Resource* res = barriers[i].UAV.pResource;
            if (!ensureTrackedLocked(res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)) continue;
            mReferencedInFrame.insert(res);
            PassEvent ev{};
            ev.kind       = EventKind::BarrierUav;
            ev.cmdList    = cmdList;
            ev.barrierRes = res;
            mEvents.push_back(std::move(ev));
        }
    }
}

void RenderDragonDumper::OnExecuteCommandLists(
    ID3D12CommandQueue*       queue,
    UINT                      numCmdLists,
    ID3D12CommandList* const* cmdLists
) noexcept {
    if (!IsRecording() || queue == nullptr || cmdLists == nullptr || numCmdLists == 0u) return;
    std::lock_guard<std::mutex> lock(mMutex);
    PassEvent ev{};
    ev.kind    = EventKind::ExecCmdLists;
    ev.queue   = queue;
    ev.execCmds.assign(cmdLists, cmdLists + numCmdLists);
    mEvents.push_back(std::move(ev));
}

void RenderDragonDumper::OnPostResourceBarrier(
    ID3D12GraphicsCommandList*    cmdList,
    UINT                          numBarriers,
    const D3D12_RESOURCE_BARRIER* barriers
) noexcept {
    if (!IsRecording() || cmdList == nullptr || barriers == nullptr || numBarriers == 0u) return;

    struct PendingCopy {
        ProbeSlot slot{};
        UINT      subres = 0u;
    };
    std::vector<PendingCopy> copies;
    ID3D12Resource* rb = nullptr;

    {
        std::lock_guard<std::mutex> lock(mMutex);
        rb = mReadbackBuf.Get();
        if (rb == nullptr || mCaptureSwapW < 2u || mCaptureSwapH < 2u || mProbes.size() >= kMaxProbeSlots) {
            return;
        }
        for (UINT i = 0u; i < numBarriers; ++i) {
            if (mProbes.size() >= kMaxProbeSlots) break;
            if (barriers[i].Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
            const auto& tr = barriers[i].Transition;
            if (tr.pResource == nullptr) continue;
            if ((tr.StateBefore & D3D12_RESOURCE_STATE_RENDER_TARGET) == 0 ||
                (tr.StateAfter & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0) {
                continue;
            }
            auto it = mTextures.find(tr.pResource);
            if (it == mTextures.end()) {
                const D3D12_RESOURCE_DESC d = tr.pResource->GetDesc();
                if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                    d.Width >= 320ull && d.Height >= 180u && mTextures.size() < 4096u) {
                    TrackedTex t{};
                    t.ptr          = tr.pResource;
                    t.width        = d.Width;
                    t.height       = d.Height;
                    t.format       = d.Format;
                    t.flags        = d.Flags;
                    t.mipLevels    = d.MipLevels;
                    t.arraySize    = d.DepthOrArraySize;
                    t.initialState = tr.StateBefore;
                    t.seqId        = mNextSeqId++;
                    it             = mTextures.emplace(tr.pResource, t).first;
                } else {
                    continue;
                }
            }
            const TrackedTex& tex = it->second;
            if (tex.width < 320ull || tex.height < 180u || tex.arraySize != 1u) {
                continue;
            }
            if (!IsSupportedProbeColorFormat(tex.format)) {
                continue;
            }
            uint32_t& cnt = mProbeCountPerRes[tr.pResource];
            if (cnt >= 2u) {
                continue;
            }
            ++cnt;

            ProbeSlot slot{};
            slot.slotIdx = static_cast<uint32_t>(mProbes.size());
            slot.passIdx = cnt;
            slot.res     = tr.pResource;
            slot.seqId   = tex.seqId;
            slot.format  = tex.format;
            slot.width   = static_cast<uint32_t>(tex.width);
            slot.height  = tex.height;
            slot.cmdList = cmdList;
            const uint32_t pw = slot.width; const uint32_t ph = slot.height;
            slot.ptX[0]  = std::min(pw / 2u, pw - 2u);
            slot.ptY[0]  = std::min(ph / 2u, ph - 2u);
            slot.ptX[1]  = std::min(pw / 2u, pw - 2u);
            slot.ptY[1]  = std::min(ph / 12u, ph - 2u);
            slot.ptX[2]  = std::min(pw / 2u, pw - 2u);
            slot.ptY[2]  = std::min((ph * 3u) / 4u, ph - 2u);

            mProbes.push_back(slot);
            PendingCopy pc{};
            pc.slot   = slot;
            pc.subres = (tr.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) ? 0u : tr.Subresource;
            copies.push_back(pc);
        }
    }

    for (const PendingCopy& pc : copies) {
        const ProbeSlot& s = pc.slot;
        for (UINT pt = 0u; pt < 3u; ++pt) {
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource                        = rb;
            dst.Type                             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst.PlacedFootprint.Offset           = (static_cast<UINT64>(s.slotIdx) * 3ull + pt) * 1024ull;
            dst.PlacedFootprint.Footprint.Format = s.format;
            dst.PlacedFootprint.Footprint.Width  = 2u;
            dst.PlacedFootprint.Footprint.Height = 2u;
            dst.PlacedFootprint.Footprint.Depth  = 1u;
            dst.PlacedFootprint.Footprint.RowPitch = 256u;

            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource        = s.res;
            src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src.SubresourceIndex = pc.subres;

            D3D12_BOX box{ s.ptX[pt], s.ptY[pt], 0u, s.ptX[pt] + 2u, s.ptY[pt] + 2u, 1u };
            cmdList->CopyTextureRegion(&dst, 0u, 0u, 0u, &src, &box);
        }
    }
}

void RenderDragonDumper::FlushLog() noexcept {
    std::vector<PassEvent>                          events;
    std::vector<ProbeSlot>                          probes;
    std::vector<TrackedTex>                         refTextures;
    std::unordered_map<ID3D12Resource*, TrackedTex> texSnapshot;
    size_t                                          totalTracked = 0u;
    Microsoft::WRL::ComPtr<ID3D12Resource>          rb;

    {
        std::lock_guard<std::mutex> lock(mMutex);
        events.swap(mEvents);
        probes.swap(mProbes);
        totalTracked = mTextures.size();
        texSnapshot  = mTextures;
        rb           = mReadbackBuf;
        for (ID3D12Resource* r : mReferencedInFrame) {
            auto it = mTextures.find(r);
            if (it != mTextures.end()) {
                refTextures.push_back(it->second);
            }
        }
        mReferencedInFrame.clear();
        mProbeCountPerRes.clear();
        mPsoCounters.clear();
    }

    std::ofstream out(GetDumpLogPath(), std::ios::out | std::ios::trunc);
    if (!out.is_open()) return;

    out << "=== VibrantPT RenderDragon D3D12 Frame Dump ===\n";
    out << "Swapchain: " << mCaptureSwapW << "x" << mCaptureSwapH << " " << DxgiFormatName(mCaptureSwapFmt)
        << " | FrameIndex: " << mCaptureFrameIdx
        << " | TrackedTex2D(>=320x180): " << totalTracked
        << " | ReferencedTex: " << refTextures.size()
        << " | Events: " << events.size()
        << " | PixelProbes: " << probes.size() << "\n\n";

    out << "[REFERENCED_TEXTURES]\n";
    for (const TrackedTex& t : refTextures) {
        std::string flagsStr;
        if (t.flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) flagsStr += "RT|";
        if (t.flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) flagsStr += "DS|";
        if (t.flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) flagsStr += "UAV|";
        if (!flagsStr.empty()) flagsStr.pop_back();
        else flagsStr = "NONE";

        const std::string dbgName = QueryDebugName(t.ptr);
        out << "RES#" << t.seqId
            << " ptr=" << static_cast<void*>(t.ptr)
            << " " << t.width << "x" << t.height
            << " fmt=" << DxgiFormatName(t.format)
            << " flags=" << flagsStr
            << " mips=" << t.mipLevels
            << " arr=" << t.arraySize
            << " init=" << FormatResourceState(t.initialState);
        if (!dbgName.empty()) {
            out << " name=\"" << dbgName << "\"";
        }
        out << "\n";
    }

    out << "\n[FRAME_PASS_LOG]\n";
    auto labelOf = [&](ID3D12Resource* r) -> std::string {
        if (r == nullptr) return "null";
        auto it = texSnapshot.find(r);
        if (it == texSnapshot.end()) {
            char b[32]{};
            std::snprintf(b, sizeof(b), "RES(%p)", static_cast<void*>(r));
            return std::string(b);
        }
        char b[96]{};
        std::snprintf(
            b, sizeof(b), "RES#%u (%llux%u %s)",
            it->second.seqId,
            static_cast<unsigned long long>(it->second.width),
            it->second.height,
            DxgiFormatName(it->second.format)
        );
        return std::string(b);
    };

    for (const PassEvent& ev : events) {
        switch (ev.kind) {
        case EventKind::OmSetRt: {
            out << "OM_SET_RT(cmd=" << static_cast<void*>(ev.cmdList)
                << ", psoSinceLast=" << ev.psoSince
                << ", numRTVs=" << ev.numRTVs << ", RTVs=[";
            for (UINT i = 0u; i < ev.numRTVs; ++i) {
                if (i > 0u) out << ", ";
                out << labelOf(ev.rtvs[i].res);
                if (ev.rtvs[i].viewFmt != DXGI_FORMAT_UNKNOWN) {
                    out << " view=" << DxgiFormatName(ev.rtvs[i].viewFmt);
                }
            }
            out << "], DSV=";
            if (ev.dsv.res != nullptr) {
                out << labelOf(ev.dsv.res);
                if (ev.dsv.viewFmt != DXGI_FORMAT_UNKNOWN) {
                    out << " view=" << DxgiFormatName(ev.dsv.viewFmt);
                }
            } else {
                out << "none";
            }
            out << ")\n";
            break;
        }
        case EventKind::Dispatch: {
            out << "DISPATCH(cmd=" << static_cast<void*>(ev.cmdList)
                << ", psoSinceLast=" << ev.psoSince
                << ", gx=" << ev.gx << ", gy=" << ev.gy << ", gz=" << ev.gz << ")\n";
            break;
        }
        case EventKind::BarrierTransition: {
            out << "BARRIER_TRANSITION(cmd=" << static_cast<void*>(ev.cmdList)
                << ", " << labelOf(ev.barrierRes)
                << ", " << FormatResourceState(ev.stateBefore)
                << " -> " << FormatResourceState(ev.stateAfter) << ")\n";
            break;
        }
        case EventKind::BarrierUav: {
            out << "BARRIER_UAV(cmd=" << static_cast<void*>(ev.cmdList)
                << ", " << labelOf(ev.barrierRes) << ")\n";
            break;
        }
        case EventKind::ExecCmdLists: {
            out << "EXEC_CMD_LISTS(queue=" << static_cast<void*>(ev.queue)
                << ", count=" << ev.execCmds.size() << ", cmds=[";
            for (size_t i = 0u; i < ev.execCmds.size(); ++i) {
                if (i > 0u) out << ", ";
                out << static_cast<void*>(ev.execCmds[i]);
            }
            out << "])\n";
            break;
        }
        }
    }

    std::unordered_map<ID3D12PipelineState*, PsoMeta> psoSnap;
    std::unordered_map<ID3D12GraphicsCommandList*, CmdSummary> cmdSnap;
    { std::lock_guard<std::mutex> lock(mMutex); psoSnap = mPsoMeta; cmdSnap = mCmdSummaries; }
    std::unordered_map<std::string, std::string> digToMat;
    {
        wchar_t exePathW[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePathW, MAX_PATH);
        std::filesystem::path matDir = std::filesystem::path(exePathW).parent_path() / L"data" / L"renderer" / L"materials";
        std::error_code ec;
        if (!std::filesystem::exists(matDir, ec)) matDir = L"C:\\XboxGames\\Minecraft for Windows\\Content\\data\\renderer\\materials";
        if (std::filesystem::exists(matDir, ec)) {
            for (const auto& ent : std::filesystem::directory_iterator(matDir, ec)) {
                if (!ent.is_regular_file()) continue;
                const std::string fn = ent.path().filename().string();
                if (fn.size() <= 13u || fn.substr(fn.size() - 13u) != ".material.bin") continue;
                const std::string mname = fn.substr(0u, fn.size() - 13u);
                std::ifstream mf(ent.path(), std::ios::binary);
                if (!mf.is_open()) continue;
                std::vector<uint8_t> buf((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
                for (size_t o = 0u; o + 32u <= buf.size(); ++o) {
                    if (buf[o] == 0x44u && buf[o+1] == 0x58u && buf[o+2] == 0x42u && buf[o+3] == 0x43u) {
                        uint32_t sz = 0u; std::memcpy(&sz, buf.data() + o + 24u, 4u);
                        if (sz >= 64u && o + sz <= buf.size()) {
                            std::string d = ExtractDxbcDigestHex(buf.data() + o, sz);
                            auto it = digToMat.find(d);
                            if (it == digToMat.end()) digToMat.emplace(std::move(d), mname);
                            else if (it->second.find(mname) == std::string::npos && it->second.size() < 48u) { it->second += "|"; it->second += mname; }
                            o += sz - 1u;
                        }
                    }
                }
            }
        }
    }
    auto nameOfPso = [&](ID3D12PipelineState* p) -> std::string {
        auto pit = psoSnap.find(p);
        if (pit == psoSnap.end()) return "untracked";
        const auto& pm = pit->second;
        auto lookup = [&](const std::string& d) -> std::string { auto it = digToMat.find(d); return (it != digToMat.end()) ? it->second : std::string(); };
        if (pm.isCompute) { std::string n = lookup(pm.csDig); return n.empty() ? ("CS:" + pm.csDig.substr(0,8)) : ("CS:" + n); }
        std::string np = lookup(pm.psDig); if (!np.empty()) return np;
        std::string nv = lookup(pm.vsDig); if (!nv.empty()) return nv;
        return "GFX:" + pm.psDig.substr(0,8);
    };
    out << "\n[SUBMISSION_ORDER_PASS_TABLE] (indexedDigests=" << digToMat.size() << " trackedPsos=" << psoSnap.size() << ")\n";
    for (const PassEvent& ev : events) {
        if (ev.kind != EventKind::ExecCmdLists) continue;
        for (size_t i = 0u; i < ev.execCmds.size(); ++i) {
            auto* cl = reinterpret_cast<ID3D12GraphicsCommandList*>(ev.execCmds[i]);
            auto cit = cmdSnap.find(cl);
            out << "  CMD[" << i << "] " << static_cast<void*>(cl);
            if (cit != cmdSnap.end()) {
                out << " draws=" << cit->second.draws << "(skip=" << cit->second.skippedDraws << ")"
                    << " disp=" << cit->second.dispatches << "(skip=" << cit->second.skippedDispatches << ") mats=[";
                for (size_t pi = 0u; pi < cit->second.psos.size(); ++pi) {
                    if (pi > 0u) out << ", ";
                    out << nameOfPso(cit->second.psos[pi]);
                }
                out << "]";
            } else { out << " (no draws/dispatches)"; }
            out << "\n";
        }
    }
    out << "\n[PIXEL_PROBES]\n";
    if (rb != nullptr && !probes.empty()) {
        void* mapped = nullptr;
        D3D12_RANGE readRange{ 0u, kReadbackBufBytes };
        if (SUCCEEDED(rb->Map(0u, &readRange, &mapped)) && mapped != nullptr) {
            const auto* base = static_cast<const uint8_t*>(mapped);
            static constexpr const char* kPtNames[3] = { "P0_CENTER", "P1_SKY", "P2_GROUND" };
            for (const ProbeSlot& s : probes) {
                out << "PROBE#" << s.slotIdx
                    << " RES#" << s.seqId
                    << " (" << s.width << "x" << s.height << " " << DxgiFormatName(s.format) << ")"
                    << " pass=" << s.passIdx
                    << " cmd=" << static_cast<void*>(s.cmdList) << "\n";
                for (uint32_t pt = 0u; pt < 3u; ++pt) {
                    const uint64_t off = (static_cast<uint64_t>(s.slotIdx) * 3ull + pt) * 1024ull;
                    out << "  " << kPtNames[pt] << " (" << s.ptX[pt] << "," << s.ptY[pt] << "): "
                        << DecodeProbePoint(s.format, base + off) << "\n";
                }
            }
            D3D12_RANGE emptyRange{ 0u, 0u };
            rb->Unmap(0u, &emptyRange);
        } else {
            out << "(Map failed)\n";
        }
    } else {
        out << "(No probes captured)\n";
    }
    out.flush();
}

} // namespace vibrantpt::hook
