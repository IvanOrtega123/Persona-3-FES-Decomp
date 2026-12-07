// Vertex normalisation for GPU backends and GsCore's side of the GsGpu interface
// (docs/graphics-compatibility.md, "GPU renderer"). Mirrors gs_raster.cpp's rasterise().
#include "p3fes/graphics/gs_gpu.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace p3fes::graphics {
namespace {

float asFloat(std::uint32_t u)
{
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}

std::uint32_t bits(std::uint64_t v, unsigned lo, unsigned count)
{
    return static_cast<std::uint32_t>((v >> lo) & ((std::uint64_t{1} << count) - 1u));
}

} // namespace

GsGpuTopology buildGpuVertices(const GsPrimitive& p, std::uint64_t xyoffset, std::vector<GsGpuVertex>& out)
{
    const auto ofx = static_cast<std::int32_t>(xyoffset & 0xFFFFu), ofy = static_cast<std::int32_t>((xyoffset >> 32) & 0xFFFFu);
    auto vert = [&](const GsVertex& gv) {
        GsGpuVertex o;
        o.x = static_cast<float>(static_cast<std::int32_t>(gv.xyz & 0xFFFFu) - ofx) / 16.0f;
        o.y = static_cast<float>(static_cast<std::int32_t>((gv.xyz >> 16) & 0xFFFFu) - ofy) / 16.0f;
        o.z = gv.hasFog ? static_cast<std::uint32_t>((gv.xyz >> 32) & 0xFFFFFFu) : static_cast<std::uint32_t>(gv.xyz >> 32);
        o.r = static_cast<float>(gv.rgbaq & 0xFF);
        o.g = static_cast<float>((gv.rgbaq >> 8) & 0xFF);
        o.b = static_cast<float>((gv.rgbaq >> 16) & 0xFF);
        o.a = static_cast<float>((gv.rgbaq >> 24) & 0xFF);
        o.q = asFloat(static_cast<std::uint32_t>(gv.rgbaq >> 32));
        o.s = asFloat(static_cast<std::uint32_t>(gv.st));
        o.t = asFloat(static_cast<std::uint32_t>(gv.st >> 32));
        o.u = static_cast<float>(gv.uv & 0x3FFFu) / 16.0f;
        o.v = static_cast<float>((gv.uv >> 16) & 0x3FFFu) / 16.0f;
        return o;
    };
    const bool gouraud = ((p.attributes >> 3) & 1u) != 0;
    auto flat = [&](GsGpuVertex& v, const GsGpuVertex& from) {
        v.r = from.r;
        v.g = from.g;
        v.b = from.b;
        v.a = from.a;
        v.flatColour = true;
    };
    switch (p.type) {
    case PrimType::Sprite: {
        const GsGpuVertex a = vert(p.vertices[0]), b = vert(p.vertices[1]);
        auto corner = [&](bool bx, bool by) {
            GsGpuVertex c = b; // colour, Z and Q of the second vertex
            c.x = bx ? b.x : a.x;
            c.u = bx ? b.u : a.u;
            c.s = bx ? b.s : a.s;
            c.y = by ? b.y : a.y;
            c.v = by ? b.v : a.v;
            c.t = by ? b.t : a.t;
            c.flatColour = c.flatZ = c.sprite = true;
            return c;
        };
        const GsGpuVertex c00 = corner(false, false), c10 = corner(true, false), c01 = corner(false, true), c11 = corner(true, true);
        out.insert(out.end(), {c00, c10, c01, c10, c11, c01});
        return GsGpuTopology::Triangles;
    }
    case PrimType::Triangle: case PrimType::TriangleStrip: case PrimType::TriangleFan: {
        GsGpuVertex v[3] = {vert(p.vertices[0]), vert(p.vertices[1]), vert(p.vertices[2])};
        if (!gouraud) {
            flat(v[0], v[2]);
            flat(v[1], v[2]);
            v[2].flatColour = true;
        }
        const bool flatZ = v[0].z == v[1].z && v[1].z == v[2].z;
        for (auto& x : v) x.flatZ = flatZ;
        out.insert(out.end(), {v[0], v[1], v[2]});
        return GsGpuTopology::Triangles;
    }
    case PrimType::Line: case PrimType::LineStrip: {
        // Stepped as gs_raster.cpp does: n = ceil(longer axis) pixels, the last one excluded.
        const GsGpuVertex a = vert(p.vertices[0]), b = vert(p.vertices[1]);
        const float len = std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y));
        const int n = std::max(1, static_cast<int>(std::ceil(len)));
        for (int i = 0; i < n; ++i) {
            const float k = static_cast<float>(i) / static_cast<float>(n);
            GsGpuVertex c = gouraud ? a : b;
            if (gouraud) {
                c.r = a.r + (b.r - a.r) * k; c.g = a.g + (b.g - a.g) * k;
                c.b = a.b + (b.b - a.b) * k; c.a = a.a + (b.a - a.a) * k;
            }
            c.z = static_cast<std::uint32_t>(a.z + (static_cast<double>(b.z) - a.z) * k);
            c.s = a.s + (b.s - a.s) * k; c.t = a.t + (b.t - a.t) * k; c.q = a.q + (b.q - a.q) * k;
            c.u = a.u + (b.u - a.u) * k; c.v = a.v + (b.v - a.v) * k;
            c.x = std::floor(a.x + (b.x - a.x) * k + 0.5f);
            c.y = std::floor(a.y + (b.y - a.y) * k + 0.5f);
            c.flatColour = c.flatZ = true;
            out.push_back(c);
        }
        return GsGpuTopology::Points;
    }
    default: {
        GsGpuVertex a = vert(p.vertices[0]);
        a.x = std::ceil(a.x);
        a.y = std::ceil(a.y);
        a.flatColour = a.flatZ = true;
        out.push_back(a);
        return GsGpuTopology::Points;
    }
    }
}

void GsCore::gpuDraw(const GsPrimitive& p)
{
    const unsigned ctx = (p.attributes >> 9) & 1u;
    GsDrawState st;
    st.frame = regs_[gsreg::Frame_1 + ctx];
    st.zbuf = regs_[gsreg::Zbuf_1 + ctx];
    st.test = regs_[gsreg::Test_1 + ctx];
    st.alpha = regs_[gsreg::Alpha_1 + ctx];
    st.tex0 = regs_[gsreg::Tex0_1 + ctx];
    st.tex1 = regs_[gsreg::Tex1_1 + ctx];
    st.clamp = regs_[gsreg::Clamp_1 + ctx];
    st.texa = regs_[gsreg::Texa];
    st.scissor = regs_[gsreg::Scissor_1 + ctx];
    st.attributes = p.attributes;
    st.fba = bits(regs_[gsreg::Fba_1 + ctx], 0, 1) != 0;
    st.pabe = bits(regs_[gsreg::Pabe], 0, 1) != 0;
    st.colclamp = bits(regs_[gsreg::ColClamp], 0, 1) != 0;
    std::vector<GsGpuVertex> vertices;
    vertices.reserve(6);
    const GsGpuTopology topo = buildGpuVertices(p, regs_[gsreg::XyOffset_1 + ctx], vertices);
    gpu_->draw(st, topo, vertices);
}

void GsCore::flushGpuUpload()
{
    if (!gpu_ || xferPixels_.empty()) return;
    gpu_->upload(xfer_.psm, xfer_.bp, xfer_.bw, xfer_.x0, xfer_.y0, xfer_.w, xferFirst_, xferPixels_);
    xferFirst_ += static_cast<std::uint32_t>(xferPixels_.size());
    xferPixels_.clear();
}

} // namespace p3fes::graphics
