// GPU backend interface for the GS (docs/graphics-compatibility.md, "GPU renderer").
//
// GsCore hands a backend the same work its software rasteriser does, in order: primitives with
// the drawing registers in effect, CLUT loads, host -> local uploads and local -> local copies.
// A backend keeps its own copy of the 4 MB local memory (on the GPU) and must give the same pixels
// as the software rasteriser (gs_raster.cpp), which stays the reference it is compared with.
// Nothing here depends on a platform or graphics API: backends live under platform/.
#pragma once

#include "p3fes/graphics/gs_core.hpp"

#include <cstdint>
#include <span>
#include <vector>

namespace p3fes::graphics {

// The drawing registers a primitive uses (context already selected by PRIM.CTXT).
struct GsDrawState {
    std::uint64_t frame = 0, zbuf = 0, test = 0, alpha = 0, tex0 = 0, tex1 = 0, clamp = 0, texa = 0, scissor = 0;
    std::uint32_t attributes = 0; // PRIM bits (IIP 3, TME 4, FGE 5, ABE 6, AA1 7, FST 8, CTXT 9, FIX 10)
    bool fba = false, pabe = false, colclamp = true;
    bool operator==(const GsDrawState&) const = default;
};

// A vertex in frame-buffer pixels (XYOFFSET applied), as the rasteriser interpolates it. A pixel
// (x, y) is covered at its integer coordinate, so a backend whose samples sit at pixel centres
// shifts positions by +0.5.
struct GsGpuVertex {
    float x = 0, y = 0;
    std::uint32_t z = 0;
    float r = 0, g = 0, b = 0, a = 0;
    float s = 0, t = 0, q = 1; // STQ (FST = 0)
    float u = 0, v = 0;        // texels (FST = 1)
    bool flatColour = false;   // colour is the same on every vertex: do not interpolate it
    bool flatZ = false;        // Z is the same on every vertex: use it exactly
    bool sprite = false;       // one of the six vertices of a sprite (c00 c10 c01 c10 c11 c01)
};

// Points are single pixels at integer positions (x, y): lines arrive already stepped into them.
enum class GsGpuTopology : std::uint8_t { Triangles, Points };

// Normalises one assembled primitive: sprites become two triangles carrying the second vertex's
// colour, Z and Q; flat-shaded primitives carry the last vertex's colour on every vertex; lines
// are stepped into the pixels gs_raster.cpp draws (last pixel excluded) and points sit on the
// pixel the rasteriser picks (ceil of the position). Appends to `out` and returns the topology.
GsGpuTopology buildGpuVertices(const GsPrimitive& p, std::uint64_t xyoffset, std::vector<GsGpuVertex>& out);

class GsGpu {
public:
    virtual ~GsGpu() = default;
    virtual void draw(const GsDrawState& state, GsGpuTopology topology, std::span<const GsGpuVertex> vertices) = 0;
    // A CLUT load the core decided on (TEX0 CLD): 256 (T8) or 16 entries from CBP in CPSM.
    virtual void loadClut(Psm cpsm, std::uint32_t cbp, bool t8, std::uint32_t csa) = 0;
    // Host -> local: pixel values in transfer order for the w-wide rectangle at (x0, y0), the
    // first of them being pixel number `first` of the transfer (a transfer may arrive in parts).
    virtual void upload(Psm psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x0, std::uint32_t y0, std::uint32_t w,
                        std::uint32_t first, std::span<const std::uint32_t> pixels) = 0;
    // Local -> local with the BITBLTBUF/TRXPOS/TRXREG values (same pixel size on both sides).
    virtual void copy(std::uint64_t bitbltbuf, std::uint64_t trxpos, std::uint64_t trxreg) = 0;
    // Copies the backend's local memory into `out` (waits for the GPU).
    virtual void download(GsLocalMemory& out) = 0;
    // Copies only `count` 256-byte blocks from `first` (wrapping at the end of the 4 MB) into
    // `out`; the rest of `out` is left as it was. The default copies everything.
    virtual void downloadBlocks(GsLocalMemory& out, std::uint32_t first, std::uint32_t count)
    {
        (void)first;
        (void)count;
        download(out);
    }
    // Replaces the backend's local memory with `in` (used once at attach time; the CLUT buffer
    // is not part of it and starts zeroed).
    virtual void uploadAll(const GsLocalMemory& in) = 0;
    [[nodiscard]] virtual std::uint64_t drawCalls() const = 0;
};

} // namespace p3fes::graphics
