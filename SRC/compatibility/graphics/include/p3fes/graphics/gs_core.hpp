// GS drawing core: the general register file (0x00-0x63), image transfers and primitive assembly
// (docs/graphics-compatibility.md). Fed with register writes by the GIF (gif.hpp).
//
// Fact (GS User's Manual ch. 3/4/7, ps2tek "GS Registers"):
// * Writing XYZ2/XYZF2 queues a vertex and draws the primitive it completes ("drawing kick");
//   XYZ3/XYZF3 queue a vertex without drawing. Writing PRIM starts a new primitive (the queue is
//   emptied). A vertex takes RGBAQ, ST, UV and FOG as they are when it is queued.
// * Attributes (IIP..FIX) come from PRIM when PRMODECONT.AC = 1, else from PRMODE.
// * BITBLTBUF/TRXPOS/TRXREG describe a transfer; writing TRXDIR starts it: 0 host -> local (data
//   through HWREG), 1 local -> host, 2 local -> local, 3 none.
// * SIGNAL: SIGLBLID.SIGID = (SIGID & ~IDMSK) | (ID & IDMSK) and CSR.SIGNAL is set. FINISH sets
//   CSR.FINISH when drawing is complete. LABEL updates SIGLBLID.LBLID the same way.
//
// Primitives are drawn into local memory by the software rasteriser (gs_raster.cpp, see
// docs/graphics-compatibility.md for what it covers) and also handed to a listener. A second SIGNAL
// while CSR.SIGNAL is still set stalls the real GS until the CPU clears it; that stall is not
// modelled (the write is applied).
#pragma once

#include "p3fes/graphics/gs_memory.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::graphics {

class GsPrivileged;

namespace gsreg {
inline constexpr std::uint8_t Prim = 0x00, Rgbaq = 0x01, St = 0x02, Uv = 0x03, Xyzf2 = 0x04, Xyz2 = 0x05,
                              Tex0_1 = 0x06, Tex0_2 = 0x07, Clamp_1 = 0x08, Clamp_2 = 0x09, Fog = 0x0A,
                              Xyzf3 = 0x0C, Xyz3 = 0x0D, Tex1_1 = 0x14, Tex1_2 = 0x15, Tex2_1 = 0x16,
                              Tex2_2 = 0x17, XyOffset_1 = 0x18, XyOffset_2 = 0x19, PrModeCont = 0x1A,
                              PrMode = 0x1B, TexClut = 0x1C, ScanMsk = 0x22, MipTbp1_1 = 0x34, MipTbp1_2 = 0x35,
                              MipTbp2_1 = 0x36, MipTbp2_2 = 0x37, Texa = 0x3B, FogCol = 0x3D, TexFlush = 0x3F,
                              Scissor_1 = 0x40, Scissor_2 = 0x41, Alpha_1 = 0x42, Alpha_2 = 0x43, Dimx = 0x44,
                              Dthe = 0x45, ColClamp = 0x46, Test_1 = 0x47, Test_2 = 0x48, Pabe = 0x49,
                              Fba_1 = 0x4A, Fba_2 = 0x4B, Frame_1 = 0x4C, Frame_2 = 0x4D, Zbuf_1 = 0x4E,
                              Zbuf_2 = 0x4F, BitBltBuf = 0x50, TrxPos = 0x51, TrxReg = 0x52, TrxDir = 0x53,
                              HwReg = 0x54, Signal = 0x60, Finish = 0x61, Label = 0x62;
inline constexpr unsigned kCount = 0x63;
// Name of a general register, or nullptr when the address names none.
[[nodiscard]] const char* name(std::uint8_t address) noexcept;
} // namespace gsreg

enum class PrimType : std::uint8_t { Point = 0, Line, LineStrip, Triangle, TriangleStrip, TriangleFan, Sprite, Reserved };

struct GsVertex {
    std::uint64_t rgbaq = 0; // RGBAQ as written (R 7:0, G 15:8, B 23:16, A 31:24, Q 63:32 float)
    std::uint64_t st = 0;    // S 31:0, T 63:32 (floats)
    std::uint64_t uv = 0;    // U 13:0, V 29:16 (fixed 10.4)
    std::uint64_t xyz = 0;   // X 15:0, Y 31:16 (fixed 12.4), Z 63:32 (XYZ2) or 55:32 (XYZF2)
    std::uint8_t fog = 0;
    bool hasFog = false; // queued through XYZF2/XYZF3 (Z is 24 bits)
};

// A primitive the GS would draw now, with the attributes in effect (PRIM bits 3..10).
struct GsPrimitive {
    PrimType type = PrimType::Point;
    std::uint16_t attributes = 0; // IIP 3, TME 4, FGE 5, ABE 6, AA1 7, FST 8, CTXT 9, FIX 10 (as in PRIM)
    std::array<GsVertex, 3> vertices{};
    unsigned vertexCount = 0;
};

class GsGpu;

class GsCore {
public:
    explicit GsCore(GsPrivileged* privileged = nullptr) : privileged_(privileged) {}

    // A write to general register `address` (0x00-0x62). HWREG feeds a host -> local transfer.
    void writeRegister(std::uint8_t address, std::uint64_t value);

    [[nodiscard]] std::uint64_t reg(std::uint8_t address) const noexcept
    {
        return address < regs_.size() ? regs_[address] : 0;
    }
    [[nodiscard]] GsLocalMemory& memory() noexcept { return memory_; }
    [[nodiscard]] const GsLocalMemory& memory() const noexcept { return memory_; }

    // Primitives the core assembled (the future rasteriser and the renderer consume them).
    void setPrimitiveListener(std::function<void(const GsPrimitive&)> l) { primitiveListener_ = std::move(l); }
    [[nodiscard]] std::uint64_t primitivesAssembled() const noexcept { return primitives_; }
    [[nodiscard]] std::uint64_t pixelsWritten() const noexcept { return pixels_; }
    // Turns the software rasteriser off (primitives are then only handed to the listener).
    void setRasterise(bool on) noexcept { rasterise_ = on; }
    // Hands every draw, CLUT load, upload and local -> local copy to a GPU backend as well
    // (gs_gpu.hpp). With the software rasteriser off, local -> host reads come from the backend.
    void setGpu(GsGpu* gpu) noexcept { gpu_ = gpu; }

    // First behaviour met that is not implemented (unknown register, reserved PRIM, mixed-depth
    // local -> local copy, ...). The harness reports it; the core keeps going without the effect.
    [[nodiscard]] const std::optional<std::string>& unsupported() const noexcept { return unsupported_; }

    // Local -> host transfer output, packed as the host -> local input would be.
    [[nodiscard]] bool hostReadPending() const noexcept { return !hostOut_.empty(); }
    [[nodiscard]] std::optional<std::uint64_t> popHostRead();

    [[nodiscard]] bool hostWriteActive() const noexcept { return xfer_.active; }

    // Every buffer that host -> local transfers wrote to, keyed by (DBP, DBW, DPSM), with the
    // bounding rectangle of the transfers (diagnostics: finding uploaded textures).
    struct UploadTarget {
        std::uint32_t bp = 0, bw = 0;
        Psm psm = Psm::Ct32;
        std::uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0; // [x0, x1) x [y0, y1)
        std::uint64_t transfers = 0;
    };
    [[nodiscard]] const std::map<std::uint64_t, UploadTarget>& uploadTargets() const noexcept { return uploads_; }

    // Primitives drawn, grouped by what they draw into and from (diagnostics: which buffers a
    // frame is built in). Pixels counts the fragments that reached the frame buffer.
    struct DrawGroup {
        PrimType type = PrimType::Point;
        bool textured = false, blended = false;
        std::uint32_t fbp = 0, fbw = 0; // FRAME.FBP in blocks (x32), FBW
        std::uint32_t fpsm = 0;         // FRAME.PSM field
        std::uint32_t tbp = 0, tbw = 0, tpsm = 0; // TEX0 when textured
        std::uint64_t primitives = 0, pixels = 0;
    };
    [[nodiscard]] const std::map<std::uint64_t, DrawGroup>& drawGroups() const noexcept { return draws_; }

private:
    struct Transfer {
        bool active = false;
        Psm psm = Psm::Ct32;
        std::uint32_t bp = 0, bw = 0;
        std::uint32_t x0 = 0, y0 = 0, w = 0, h = 0;
        std::uint32_t x = 0, y = 0; // next pixel, relative to (x0, y0)
        std::uint64_t pending = 0;  // bits not yet forming a whole pixel
        unsigned pendingBits = 0;
    };

    void startTransfer(std::uint32_t xdir);
    void hostWrite(std::uint64_t data);
    void localToLocal();
    void localToHost();
    void queueVertex(std::uint64_t xyz, bool fog, bool kick);
    void note(std::string what);
    void noteDraw(const GsPrimitive& p, std::uint64_t pixels);
    // gs_gpu.cpp
    void gpuDraw(const GsPrimitive& p);
    void flushGpuUpload();
    [[nodiscard]] std::uint16_t attributes() const noexcept;
    // gs_raster.cpp
    void loadClut(std::uint64_t tex0);
    void rasterise(const GsPrimitive& p);
    struct Fragment;
    struct DrawState;
    void drawFragment(const DrawState& st, const Fragment& f);
    [[nodiscard]] std::uint32_t sampleTexture(const DrawState& st, std::int32_t u, std::int32_t v) const;

    GsPrivileged* privileged_;
    GsLocalMemory memory_;
    std::array<std::uint64_t, gsreg::kCount> regs_{};
    // CLUT buffer (entries as stored in memory: 32-bit or 16-bit values) and CBP0/CBP1.
    std::array<std::uint32_t, 512> clut_{};
    std::uint32_t cbp0_ = 0, cbp1_ = 0;
    bool rasterise_ = true;
    std::uint64_t pixels_ = 0;
    Transfer xfer_;
    std::deque<std::uint64_t> hostOut_;
    std::array<GsVertex, 3> queue_{};
    unsigned queued_ = 0; // vertices in the queue (0..needed)
    std::uint64_t primitives_ = 0;
    std::function<void(const GsPrimitive&)> primitiveListener_;
    std::optional<std::string> unsupported_;
    std::map<std::uint64_t, UploadTarget> uploads_;
    std::map<std::uint64_t, DrawGroup> draws_;
    GsGpu* gpu_ = nullptr;
    std::vector<std::uint32_t> xferPixels_; // host -> local pixels not yet handed to gpu_
    std::uint32_t xferFirst_ = 0;           // transfer index of xferPixels_[0]
};

} // namespace p3fes::graphics
