// GS local memory and drawing on the GPU through Direct3D 11 (docs/graphics-compatibility.md,
// "GPU renderer").
//
// Design (Decision): the 4 MB local memory is one raw buffer on the GPU, laid out exactly as
// GsLocalMemory (32-bit words), followed by the 512-entry CLUT buffer. Draws are rasterised by
// Direct3D (positions shifted by +0.5 so its pixel-centre samples fall on the GS's integer
// coordinates) into no render target at all: the pixel shader is a port of gs_raster.cpp's
// drawFragment/sampleTexture and gs_memory.cpp's swizzle, reading and writing the buffer through
// a rasterizer-ordered view, so overlapping primitives blend in submission order as on the GS.
// Uploads, local -> local copies and CLUT loads are compute shaders on the same buffer.
// Direct3D 11 orders UAV accesses between draws and dispatches, so the order of the GIF stream
// is kept across operations.
#include "p3fes/platform/d3d11_gs.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace p3fes::platform {
namespace {

using Microsoft::WRL::ComPtr;
using graphics::GsDrawState;
using graphics::GsGpuTopology;
using graphics::GsGpuVertex;
using graphics::GsLocalMemory;
using graphics::Psm;

constexpr UINT kMemBytes = graphics::kGsMemoryBytes;
constexpr UINT kBufferBytes = kMemBytes + 512u * 4u; // + CLUT

// ---- Shaders ---------------------------------------------------------------------------------
// HLSL in platform/windows/graphics/shaders/, compiled by fxc while building (CMakeLists.txt):
// const BYTE arrays, so nothing is compiled at run time.
#include "kGsClutCs.h"
#include "kGsCopyCs.h"
#include "kGsPs.h"
#include "kGsPsDouble.h"
#include "kGsPsRov.h"
#include "kGsPsRovDouble.h"
#include "kGsUploadCs.h"
#include "kGsVs.h"

// ---- host side --------------------------------------------------------------------------------

std::uint32_t bits(std::uint64_t v, unsigned lo, unsigned count)
{
    return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << count) - 1u));
}

struct GpuVertex {
    float x, y, zf;
    std::uint32_t zc, flags;
    float r, g, b, a, s, t, q, u, v;
};
static_assert(sizeof(GpuVertex) == 56);

struct DrawCb {
    std::uint32_t fpsm, fbp, fbw, zpsm;
    std::uint32_t zbp, zmsk, tme, fst;
    std::uint32_t abe, tpsm, tbp, tbw;
    std::int32_t tw, th;
    std::uint32_t tcc, tfx;
    std::uint32_t cpsm32, csa, lcm, mmag;
    std::uint32_t mmin, lodL;
    float lodK;
    std::uint32_t wms;
    std::uint32_t wmt;
    std::int32_t minu, maxu, minv;
    std::int32_t maxv;
    std::uint32_t aem, ta0, ta1;
    std::uint32_t ate, atst;
    std::int32_t aref;
    std::uint32_t afail;
    std::uint32_t date, datm, zte, ztst;
    std::uint32_t ba, bb, bc, bd;
    std::uint32_t fix, fba, pabe, colclamp;
    std::uint32_t fbmsk;
    std::int32_t sx0, sx1, sy0;
    std::int32_t sy1;
    std::uint32_t zmax, tri, iip;
};
static_assert(sizeof(DrawCb) == 224);

// The DrawState of gs_raster.cpp's rasterise(); false when the software rasteriser would not draw.
bool makeDrawCb(const GsDrawState& s, DrawCb& cb)
{
    cb = DrawCb{};
    const auto fpsm = graphics::psmFromField(bits(s.frame, 24, 6));
    if (!fpsm || graphics::transferBits(*fpsm) < 16) return false;
    const auto zpsm = graphics::psmFromField(bits(s.zbuf, 24, 4) | 0x30u).value_or(Psm::Z32);
    cb.fpsm = static_cast<std::uint32_t>(*fpsm);
    cb.fbp = bits(s.frame, 0, 9) * 32u;
    cb.fbw = bits(s.frame, 16, 6);
    cb.fbmsk = static_cast<std::uint32_t>(s.frame >> 32);
    cb.zpsm = static_cast<std::uint32_t>(zpsm);
    cb.zbp = bits(s.zbuf, 0, 9) * 32u;
    cb.zmsk = (bits(s.zbuf, 32, 1) != 0 || bits(s.test, 16, 1) == 0) ? 1u : 0u;
    const unsigned zbits = graphics::transferBits(zpsm);
    cb.zmax = zbits >= 32 ? 0xFFFFFFFFu : ((1u << zbits) - 1u);
    cb.tme = (s.attributes >> 4) & 1u;
    cb.abe = (s.attributes >> 6) & 1u;
    cb.fst = (s.attributes >> 8) & 1u;
    if (cb.tme) {
        const auto tpsm = graphics::psmFromField(bits(s.tex0, 20, 6));
        if (!tpsm) return false;
        cb.tpsm = static_cast<std::uint32_t>(*tpsm);
        cb.tbp = bits(s.tex0, 0, 14);
        cb.tbw = bits(s.tex0, 14, 6);
        cb.tw = static_cast<std::int32_t>(1u << std::min(10u, bits(s.tex0, 26, 4)));
        cb.th = static_cast<std::int32_t>(1u << std::min(10u, bits(s.tex0, 30, 4)));
    } else {
        cb.tw = cb.th = 1;
    }
    cb.tcc = bits(s.tex0, 34, 1);
    cb.tfx = bits(s.tex0, 35, 2);
    cb.cpsm32 = graphics::psmFromField(bits(s.tex0, 51, 4)).value_or(Psm::Ct32) == Psm::Ct32 ? 1u : 0u;
    cb.csa = bits(s.tex0, 56, 5);
    cb.lcm = bits(s.tex1, 0, 1);
    cb.mmag = bits(s.tex1, 5, 1);
    cb.mmin = bits(s.tex1, 6, 3);
    cb.lodL = bits(s.tex1, 19, 2);
    cb.lodK = static_cast<float>(static_cast<std::int32_t>(bits(s.tex1, 32, 12) << 20) >> 20) / 16.0f;
    cb.wms = bits(s.clamp, 0, 2);
    cb.wmt = bits(s.clamp, 2, 2);
    cb.minu = static_cast<std::int32_t>(bits(s.clamp, 4, 10));
    cb.maxu = static_cast<std::int32_t>(bits(s.clamp, 14, 10));
    cb.minv = static_cast<std::int32_t>(bits(s.clamp, 24, 10));
    cb.maxv = static_cast<std::int32_t>(bits(s.clamp, 34, 10));
    cb.ta0 = bits(s.texa, 0, 8);
    cb.aem = bits(s.texa, 15, 1);
    cb.ta1 = bits(s.texa, 32, 8);
    cb.ate = bits(s.test, 0, 1);
    cb.atst = bits(s.test, 1, 3);
    cb.aref = static_cast<std::int32_t>(bits(s.test, 4, 8));
    cb.afail = bits(s.test, 12, 2);
    cb.date = bits(s.test, 14, 1);
    cb.datm = bits(s.test, 15, 1);
    cb.zte = bits(s.test, 16, 1);
    cb.ztst = bits(s.test, 17, 2);
    cb.ba = bits(s.alpha, 0, 2);
    cb.bb = bits(s.alpha, 2, 2);
    cb.bc = bits(s.alpha, 4, 2);
    cb.bd = bits(s.alpha, 6, 2);
    cb.fix = bits(s.alpha, 32, 8);
    cb.fba = s.fba ? 1u : 0u;
    cb.pabe = s.pabe ? 1u : 0u;
    cb.colclamp = s.colclamp ? 1u : 0u;
    cb.sx0 = static_cast<std::int32_t>(bits(s.scissor, 0, 11));
    cb.sx1 = static_cast<std::int32_t>(bits(s.scissor, 16, 11));
    cb.sy0 = static_cast<std::int32_t>(bits(s.scissor, 32, 11));
    cb.sy1 = static_cast<std::int32_t>(bits(s.scissor, 48, 11));
    cb.iip = (s.attributes >> 3) & 1u;
    return true;
}

class D3d11Gs final : public graphics::GsGpu {
public:
    bool init(bool warp, std::string* error, D3d11GsInfo* info)
    {
        auto fail = [&](const std::string& what) {
            if (error && error->empty()) *error = what;
            return false;
        };
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1};
        HRESULT hr = E_FAIL;
        if (!warp)
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device_,
                                   nullptr, &ctx_);
        if (FAILED(hr))
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1, D3D11_SDK_VERSION, &device_, nullptr,
                                   &ctx_);
        if (FAILED(hr)) return fail("no Direct3D 11.1 device");
        D3D11_FEATURE_DATA_D3D11_OPTIONS2 o2{};
        if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &o2, sizeof o2))) rov_ = o2.ROVsSupported != 0;
        D3D11_FEATURE_DATA_D3D11_OPTIONS o1{};
        if (SUCCEEDED(device_->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &o1, sizeof o1)))
            doubles_ = o1.ExtendedDoublesShaderInstructions != 0;
        if (info) {
            ComPtr<IDXGIDevice> dxgi;
            ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(device_.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc))) {
                for (const wchar_t* p = desc.Description; *p; ++p) info->adapter += static_cast<char>(*p < 128 ? *p : '?');
            }
            info->rasterizerOrdered = rov_;
            info->exactDivision = doubles_;
        }

        // Shaders (bytecode built in; the pixel shader variant follows the device's ROV and double support).
        const BYTE* ps = rov_ ? (doubles_ ? kGsPsRovDouble : kGsPsRov) : (doubles_ ? kGsPsDouble : kGsPs);
        const SIZE_T psSize = rov_ ? (doubles_ ? sizeof kGsPsRovDouble : sizeof kGsPsRov)
                                   : (doubles_ ? sizeof kGsPsDouble : sizeof kGsPs);
        if (FAILED(device_->CreateComputeShader(kGsUploadCs, sizeof kGsUploadCs, nullptr, &csUpload_)) ||
            FAILED(device_->CreateComputeShader(kGsCopyCs, sizeof kGsCopyCs, nullptr, &csCopy_)) ||
            FAILED(device_->CreateComputeShader(kGsClutCs, sizeof kGsClutCs, nullptr, &csClut_)))
            return fail("compute shader creation failed");
        if (FAILED(device_->CreateVertexShader(kGsVs, sizeof kGsVs, nullptr, &vs_)))
            return fail("vertex shader creation failed");
        if (FAILED(device_->CreatePixelShader(ps, psSize, nullptr, &ps_)))
            return fail("pixel shader creation failed");
        const D3D11_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"ZF", 0, DXGI_FORMAT_R32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"ZC", 0, DXGI_FORMAT_R32_UINT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"FLAGS", 0, DXGI_FORMAT_R32_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"STQ", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"UV", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        if (FAILED(device_->CreateInputLayout(layout, 7, kGsVs, sizeof kGsVs, &layout_)))
            return fail("input layout creation failed");

        // The local memory (+ CLUT) as one raw buffer, and its readback copy.
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = kBufferBytes;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        std::vector<std::uint32_t> zero(kBufferBytes / 4u, 0u);
        D3D11_SUBRESOURCE_DATA init{zero.data(), 0, 0};
        if (FAILED(device_->CreateBuffer(&bd, &init, &mem_))) return fail("local memory buffer creation failed");
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = DXGI_FORMAT_R32_TYPELESS;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = kBufferBytes / 4u;
        ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(device_->CreateUnorderedAccessView(mem_.Get(), &ud, &memUav_))) return fail("local memory view creation failed");
        D3D11_BUFFER_DESC sd{};
        sd.ByteWidth = kMemBytes;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(device_->CreateBuffer(&sd, nullptr, &staging_))) return fail("readback buffer creation failed");

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = FALSE;
        if (FAILED(device_->CreateRasterizerState(&rd, &raster_))) return fail("rasterizer state creation failed");
        if (!makeConstantBuffer(sizeof(DrawCb), drawCb_) || !makeConstantBuffer(64, computeCb_))
            return fail("constant buffer creation failed");
        return true;
    }

    void draw(const GsDrawState& state, GsGpuTopology topology, std::span<const GsGpuVertex> vertices) override
    {
        if (vertices.empty()) return;
        if (!pending_.empty() && (!(state == state_) || topology != topology_)) flush();
        state_ = state;
        topology_ = topology;
        if (topology == GsGpuTopology::Triangles) {
            // One record per Direct3D triangle; a sprite's two triangles both carry its corners.
            for (std::size_t k = 0; k + 3 <= vertices.size(); k += 3) {
                const bool sprite = vertices[k].sprite;
                const std::size_t s0 = sprite ? (k / 6) * 6 : k;
                const GsGpuVertex* rv[3] = {&vertices[s0], sprite ? &vertices[s0 + 4] : &vertices[k + 1],
                                            sprite ? &vertices[s0 + 4] : &vertices[k + 2]};
                for (const GsGpuVertex* v : rv) {
                    float z;
                    std::memcpy(&z, &v->z, 4);
                    const float f[12] = {v->x, v->y, z, v->r, v->g, v->b, v->a, v->s, v->t, v->q, v->u, v->v};
                    records_.insert(records_.end(), f, f + 12);
                }
                float kind;
                const std::uint32_t kv = sprite ? 1u : 0u;
                std::memcpy(&kind, &kv, 4);
                records_.insert(records_.end(), {kind, 0.0f, 0.0f, 0.0f});
            }
        }
        for (const GsGpuVertex& v : vertices) {
            GpuVertex g{};
            g.x = v.x;
            g.y = v.y;
            g.zf = static_cast<float>(v.z);
            g.zc = v.z;
            g.flags = (v.flatZ ? 1u : 0u) | (v.flatColour ? 2u : 0u);
            g.r = v.r; g.g = v.g; g.b = v.b; g.a = v.a;
            g.s = v.s; g.t = v.t; g.q = v.q;
            g.u = v.u; g.v = v.v;
            pending_.push_back(g);
        }
        // Without rasterizer-ordered views the pixels of one draw call may land in any order,
        // so each primitive is its own draw call (Direct3D orders UAV writes between them).
        if (!rov_ || pending_.size() >= 65536) flush();
    }

    void loadClut(Psm cpsm, std::uint32_t cbp, bool t8, std::uint32_t csa) override
    {
        flush();
        const std::uint32_t p[4] = {static_cast<std::uint32_t>(cpsm), cbp, t8 ? 1u : 0u, csa};
        ctx_->UpdateSubresource(computeCb_.Get(), 0, nullptr, p, 0, 0);
        dispatch(csClut_.Get(), nullptr, nullptr, 1, 1);
    }

    void upload(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t w,
                std::uint32_t first, std::span<const std::uint32_t> pixels) override
    {
        if (pixels.empty() || w == 0) return;
        flush();
        const auto count = static_cast<std::uint32_t>(pixels.size());
        if (!ensureStructured(uploadBuf_, uploadSrv_, nullptr, uploadCapacity_, count, false)) return;
        D3D11_BOX box{0, 0, 0, count * 4u, 1, 1};
        ctx_->UpdateSubresource(uploadBuf_.Get(), 0, &box, pixels.data(), 0, 0);
        const auto [gx, gy, stride] = grid(count);
        const std::uint32_t p[16] = {static_cast<std::uint32_t>(psm), bp, bw, x0, y0, w, first, count, stride};
        ctx_->UpdateSubresource(computeCb_.Get(), 0, nullptr, p, 0, 0);
        dispatch(csUpload_.Get(), uploadSrv_.Get(), nullptr, gx, gy);
    }

    void copy(std::uint64_t blt, std::uint64_t pos, std::uint64_t size) override
    {
        const auto spsm = graphics::psmFromField(bits(blt, 24, 6));
        const auto dpsm = graphics::psmFromField(bits(blt, 56, 6));
        if (!spsm || !dpsm || graphics::transferBits(*spsm) != graphics::transferBits(*dpsm)) return;
        const std::uint32_t w = bits(size, 0, 12), h = bits(size, 32, 12);
        if (w == 0 || h == 0) return;
        flush();
        const std::uint32_t count = w * h;
        if (!ensureStructured(tmpBuf_, nullptr, &tmpUav_, tmpCapacity_, count, true)) return;
        const auto [gx, gy, stride] = grid(count);
        for (std::uint32_t scatter = 0; scatter < 2; ++scatter) {
            const std::uint32_t p[16] = {static_cast<std::uint32_t>(*spsm), bits(blt, 0, 14), bits(blt, 16, 6),
                                         bits(pos, 0, 11), bits(pos, 16, 11), static_cast<std::uint32_t>(*dpsm),
                                         bits(blt, 32, 14), bits(blt, 48, 6), bits(pos, 32, 11), bits(pos, 48, 11),
                                         w, count, stride, scatter};
            ctx_->UpdateSubresource(computeCb_.Get(), 0, nullptr, p, 0, 0);
            dispatch(csCopy_.Get(), nullptr, tmpUav_.Get(), gx, gy);
        }
    }

    void download(GsLocalMemory& out) override
    {
        flush();
        D3D11_BOX box{0, 0, 0, kMemBytes, 1, 1};
        ctx_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, mem_.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
        std::memcpy(out.wordData(), m.pData, kMemBytes);
        ctx_->Unmap(staging_.Get(), 0);
    }

    void downloadBlocks(GsLocalMemory& out, std::uint32_t first, std::uint32_t count) override
    {
        constexpr std::uint32_t kBlocks = kMemBytes / 256u;
        if (count >= kBlocks) {
            download(out);
            return;
        }
        flush();
        first %= kBlocks;
        const std::uint32_t part1 = std::min(count, kBlocks - first);
        const std::uint32_t parts[2][2] = {{first, part1}, {0, count - part1}};
        for (const auto& part : parts) {
            if (part[1] == 0) continue;
            D3D11_BOX box{part[0] * 256u, 0, 0, (part[0] + part[1]) * 256u, 1, 1};
            ctx_->CopySubresourceRegion(staging_.Get(), 0, part[0] * 256u, 0, 0, mem_.Get(), 0, &box);
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
        for (const auto& part : parts)
            if (part[1] != 0)
                std::memcpy(out.wordData() + part[0] * 64u, static_cast<const std::uint8_t*>(m.pData) + part[0] * 256u,
                            part[1] * 256u);
        ctx_->Unmap(staging_.Get(), 0);
    }

    void uploadAll(const GsLocalMemory& in) override
    {
        flush();
        D3D11_BOX box{0, 0, 0, kMemBytes, 1, 1};
        ctx_->UpdateSubresource(mem_.Get(), 0, &box, in.words().data(), 0, 0);
    }

    [[nodiscard]] std::uint64_t drawCalls() const override { return drawCalls_; }

private:
    struct Grid {
        UINT gx, gy;
        std::uint32_t stride;
    };
    static Grid grid(std::uint32_t count)
    {
        const std::uint32_t groups = (count + 255u) / 256u;
        const std::uint32_t gx = std::min<std::uint32_t>(groups, 32768u);
        return {gx, (groups + gx - 1u) / gx, gx * 256u};
    }

    bool makeConstantBuffer(UINT bytes, ComPtr<ID3D11Buffer>& out)
    {
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = bytes;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(device_->CreateBuffer(&d, nullptr, &out));
    }

    bool ensureStructured(ComPtr<ID3D11Buffer>& buf, ComPtr<ID3D11ShaderResourceView>& srv, ComPtr<ID3D11UnorderedAccessView>* uav,
                          std::uint32_t& capacity, std::uint32_t count, bool writable)
    {
        if (count <= capacity && buf) return true;
        const std::uint32_t n = std::max(count, std::max(capacity * 2u, 4096u));
        buf.Reset();
        srv.Reset();
        if (uav) uav->Reset();
        D3D11_BUFFER_DESC d{};
        d.ByteWidth = n * 4u;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = writable ? D3D11_BIND_UNORDERED_ACCESS : D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = 4;
        if (FAILED(device_->CreateBuffer(&d, nullptr, &buf))) return false;
        if (writable) {
            if (FAILED(device_->CreateUnorderedAccessView(buf.Get(), nullptr, uav->GetAddressOf()))) return false;
        } else if (FAILED(device_->CreateShaderResourceView(buf.Get(), nullptr, &srv))) {
            return false;
        }
        capacity = n;
        return true;
    }
    bool ensureStructured(ComPtr<ID3D11Buffer>& buf, std::nullptr_t, ComPtr<ID3D11UnorderedAccessView>* uav,
                          std::uint32_t& capacity, std::uint32_t count, bool writable)
    {
        ComPtr<ID3D11ShaderResourceView> none;
        return ensureStructured(buf, none, uav, capacity, count, writable);
    }

    void dispatch(ID3D11ComputeShader* cs, ID3D11ShaderResourceView* srv, ID3D11UnorderedAccessView* extra, UINT gx, UINT gy)
    {
        ID3D11UnorderedAccessView* uavs[2] = {memUav_.Get(), extra};
        ctx_->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 0, nullptr, nullptr); // unbind from PS
        ctx_->CSSetShader(cs, nullptr, 0);
        ctx_->CSSetConstantBuffers(0, 1, computeCb_.GetAddressOf());
        ctx_->CSSetShaderResources(0, 1, &srv);
        ctx_->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
        ctx_->Dispatch(gx, gy, 1);
        ID3D11UnorderedAccessView* none[2] = {nullptr, nullptr};
        ctx_->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    }

    void flush()
    {
        if (pending_.empty()) return;
        DrawCb cb;
        if (!makeDrawCb(state_, cb)) {
            pending_.clear();
            records_.clear();
            return;
        }
        const auto bytes = static_cast<UINT>(pending_.size() * sizeof(GpuVertex));
        if (!vb_ || bytes > vbBytes_) {
            vb_.Reset();
            D3D11_BUFFER_DESC d{};
            d.ByteWidth = std::max<UINT>(bytes, 1u << 20);
            d.Usage = D3D11_USAGE_DYNAMIC;
            d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device_->CreateBuffer(&d, nullptr, &vb_))) {
                pending_.clear();
                records_.clear();
                return;
            }
            vbBytes_ = d.ByteWidth;
        }
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx_->Map(vb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            pending_.clear();
            records_.clear();
            return;
        }
        std::memcpy(m.pData, pending_.data(), bytes);
        ctx_->Unmap(vb_.Get(), 0);
        cb.tri = topology_ == GsGpuTopology::Triangles ? 1u : 0u;
        ctx_->UpdateSubresource(drawCb_.Get(), 0, nullptr, &cb, 0, 0);
        ID3D11ShaderResourceView* recSrv = nullptr;
        if (cb.tri) {
            const auto recBytes = static_cast<UINT>(records_.size() * sizeof(float));
            if (!recBuf_ || recBytes > recBytes_) {
                recBuf_.Reset();
                recSrv_.Reset();
                D3D11_BUFFER_DESC d{};
                d.ByteWidth = std::max<UINT>(recBytes, 1u << 20);
                d.Usage = D3D11_USAGE_DYNAMIC;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                d.StructureByteStride = 16;
                if (FAILED(device_->CreateBuffer(&d, nullptr, &recBuf_)) ||
                    FAILED(device_->CreateShaderResourceView(recBuf_.Get(), nullptr, &recSrv_))) {
                    pending_.clear();
                    records_.clear();
                    return;
                }
                recBytes_ = d.ByteWidth;
            }
            D3D11_MAPPED_SUBRESOURCE rm{};
            if (FAILED(ctx_->Map(recBuf_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &rm))) {
                pending_.clear();
                records_.clear();
                return;
            }
            std::memcpy(rm.pData, records_.data(), recBytes);
            ctx_->Unmap(recBuf_.Get(), 0);
            recSrv = recSrv_.Get();
        }

        const UINT stride = sizeof(GpuVertex), offset = 0;
        ctx_->IASetInputLayout(layout_.Get());
        ctx_->IASetVertexBuffers(0, 1, vb_.GetAddressOf(), &stride, &offset);
        ctx_->IASetPrimitiveTopology(topology_ == GsGpuTopology::Points ? D3D11_PRIMITIVE_TOPOLOGY_POINTLIST
                                                                        : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        ctx_->PSSetShader(ps_.Get(), nullptr, 0);
        ctx_->PSSetConstantBuffers(0, 1, drawCb_.GetAddressOf());
        ctx_->PSSetShaderResources(0, 1, &recSrv);
        ctx_->RSSetState(raster_.Get());
        const D3D11_VIEWPORT vp{0, 0, 2048, 2048, 0, 1};
        ctx_->RSSetViewports(1, &vp);
        ctx_->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 1, memUav_.GetAddressOf(), nullptr);
        ctx_->Draw(static_cast<UINT>(pending_.size()), 0);
        ++drawCalls_;
        pending_.clear();
        records_.clear();
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<ID3D11Buffer> mem_, staging_, drawCb_, computeCb_, vb_, uploadBuf_, tmpBuf_;
    ComPtr<ID3D11UnorderedAccessView> memUav_, tmpUav_;
    ComPtr<ID3D11ShaderResourceView> uploadSrv_;
    ComPtr<ID3D11ComputeShader> csUpload_, csCopy_, csClut_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11InputLayout> layout_;
    ComPtr<ID3D11RasterizerState> raster_;
    UINT vbBytes_ = 0;
    std::uint32_t uploadCapacity_ = 0, tmpCapacity_ = 0;
    bool rov_ = false;
    GsDrawState state_;
    GsGpuTopology topology_ = GsGpuTopology::Triangles;
    std::vector<GpuVertex> pending_;
    std::vector<float> records_;
    ComPtr<ID3D11Buffer> recBuf_;
    ComPtr<ID3D11ShaderResourceView> recSrv_;
    UINT recBytes_ = 0;
    bool doubles_ = false;
    std::uint64_t drawCalls_ = 0;
};

} // namespace

std::unique_ptr<graphics::GsGpu> openD3d11Gs(bool warp, std::string* error, D3d11GsInfo* info)
{
    auto gs = std::make_unique<D3d11Gs>();
    if (!gs->init(warp, error, info)) return nullptr;
    return gs;
}

} // namespace p3fes::platform
