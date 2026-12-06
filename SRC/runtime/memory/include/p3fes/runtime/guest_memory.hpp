// Guest Emotion Engine memory: 32 MiB RDRAM, 16 KiB scratchpad, the fixed
// virtual-to-physical translation the game runs under, and MMIO dispatch.
//
// Design notes and sources: docs/guest-memory.md. Summary of the contract:
//
//  * All guest data is little-endian, as on the EE. The host must be
//    little-endian too (static_assert in guest_memory.cpp).
//  * Every access must be naturally aligned (2/4/8/16 bytes). Instructions
//    that ignore low address bits (LQ/SQ force 16-byte alignment) or merge
//    partial words (LWL/LWR/LDL/LDR/SWL/SWR/SDL/SDR) are the CPU's job: the
//    interpreter masks/merges and calls the aligned accessors here.
//  * Translation is a fixed model of the mappings the PS2 kernel sets up, not a
//    TLB emulation. Addresses outside the model fault as Unmapped.
//  * Accesses that land in the physical hardware window (0x10000000-0x1FFFFFFF)
//    go to MMIO devices. Unclaimed MMIO goes to a logging placeholder that
//    reads zero and discards writes; it is NOT a hardware implementation.
//
// This header is the public API of the p3fes_guest_memory target.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace p3fes::runtime {

// ---------------------------------------------------------------------------
// Layout constants
// ---------------------------------------------------------------------------

inline constexpr std::uint32_t kRdramSize = 32u * 1024u * 1024u; // 0x02000000
inline constexpr std::uint32_t kScratchpadSize = 16u * 1024u;    // 0x4000
inline constexpr std::uint32_t kScratchpadBase = 0x70000000u;    // virtual (kuseg, TLB-mapped)

// Physical address window that holds hardware registers, VU memory, GS
// privileged registers, IOP RAM and the BIOS ROM. Everything here is MMIO.
inline constexpr std::uint32_t kPhysMmioBase = 0x10000000u;
inline constexpr std::uint32_t kPhysMmioEnd = 0x20000000u; // exclusive

// Well-known physical MMIO ranges (docs/guest-memory.md section 2). Provided so
// devices can be registered without magic numbers; nothing here implements them.
inline constexpr std::uint32_t kPhysEeRegsBase = 0x10000000u; // timers, IPU, GIF, VIF, DMAC, INTC...
inline constexpr std::uint32_t kPhysEeRegsSize = 0x00010000u;
inline constexpr std::uint32_t kPhysVuMemBase = 0x11000000u;  // VU0/VU1 micro and data memory
inline constexpr std::uint32_t kPhysVuMemSize = 0x00010000u;
inline constexpr std::uint32_t kPhysGsPrivBase = 0x12000000u; // GS privileged registers
inline constexpr std::uint32_t kPhysGsPrivSize = 0x00002000u;
inline constexpr std::uint32_t kPhysIopRamBase = 0x1C000000u; // IOP RAM as seen from the EE
inline constexpr std::uint32_t kPhysIopRamSize = 0x00200000u;
inline constexpr std::uint32_t kPhysBiosBase = 0x1FC00000u;   // BIOS ROM
inline constexpr std::uint32_t kPhysBiosSize = 0x00400000u;

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------

// A 128-bit guest quantity (LQ/SQ, LQC2/SQC2). lo holds bytes 0-7 of the
// little-endian memory image, hi bytes 8-15.
struct U128 {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;
    friend bool operator==(const U128&, const U128&) = default;
};

// ---------------------------------------------------------------------------
// Address translation
// ---------------------------------------------------------------------------

enum class Region : std::uint8_t {
    Unmapped,   // no mapping in the fixed model: the access faults
    Rdram,      // offset = byte offset into RDRAM
    Scratchpad, // offset = byte offset into the scratchpad
    Mmio,       // offset = physical address (kPhysMmioBase <= offset < kPhysMmioEnd)
};

// Which address-space window produced the mapping. Carried for diagnostics and
// for later cache/timing modelling; the data path treats all views of RDRAM alike.
enum class View : std::uint8_t {
    None,
    Kuseg,               // 0x00000000-0x01FFFFFF  RDRAM (cached, TLB-mapped by the kernel)
    KusegUncached,       // 0x20100000-0x21FFFFFF  RDRAM uncached mirror (first MiB not mapped)
    KusegUncachedAccel,  // 0x30100000-0x31FFFFFF  RDRAM uncached-accelerated mirror (ditto)
    KusegHardware,       // 0x10000000-0x1FFFFFFF  hardware window (identity)
    KusegScratchpad,     // 0x70000000-0x70003FFF  scratchpad
    Kseg0,               // 0x80000000-0x9FFFFFFF  physical, cached
    Kseg1,               // 0xA0000000-0xBFFFFFFF  physical, uncached
};

struct Translation {
    Region region = Region::Unmapped;
    View view = View::None;
    std::uint32_t offset = 0;
    [[nodiscard]] bool mapped() const noexcept { return region != Region::Unmapped; }
};

// Pure function of the virtual address. Does not check alignment or size.
[[nodiscard]] Translation translate(std::uint32_t vaddr) noexcept;

// ---------------------------------------------------------------------------
// Faults
// ---------------------------------------------------------------------------

enum class AccessType : std::uint8_t { Read, Write };

enum class FaultKind : std::uint8_t {
    None,
    Misaligned, // address not a multiple of the access size (EE: AdEL / AdES)
    Unmapped,   // no mapping (EE: TLB refill / bus error depending on region)
    CrossesEnd, // access starts inside a region but runs past its end (cannot
                // happen for naturally aligned accesses; kept for range APIs)
};

struct AccessResult {
    FaultKind fault = FaultKind::None;
    [[nodiscard]] bool ok() const noexcept { return fault == FaultKind::None; }
};

// Thrown by the throwing convenience accessors and the bulk APIs.
class GuestMemoryFault : public std::runtime_error {
public:
    GuestMemoryFault(FaultKind kind, AccessType access, std::uint32_t vaddr, std::uint32_t size);
    [[nodiscard]] FaultKind kind() const noexcept { return kind_; }
    [[nodiscard]] AccessType access() const noexcept { return access_; }
    [[nodiscard]] std::uint32_t vaddr() const noexcept { return vaddr_; }
    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }

private:
    FaultKind kind_;
    AccessType access_;
    std::uint32_t vaddr_;
    std::uint32_t size_;
};

// ---------------------------------------------------------------------------
// MMIO
// ---------------------------------------------------------------------------

struct MmioAccess {
    std::uint32_t paddr = 0; // physical address, naturally aligned to size
    std::uint32_t vaddr = 0; // the guest virtual address used (diagnostics)
    std::uint8_t size = 0;   // 1, 2, 4, 8 or 16 bytes
};

// A device that claims a physical range. Values are passed zero-extended in a
// U128 (for sizes below 16 only the low `size` bytes are meaningful).
class MmioDevice {
public:
    virtual ~MmioDevice() = default;
    [[nodiscard]] virtual const char* name() const noexcept = 0;
    virtual U128 read(const MmioAccess& access) = 0;
    virtual void write(const MmioAccess& access, U128 value) = 0;
};

struct MmioEvent {
    AccessType access = AccessType::Read;
    MmioAccess where;
    U128 value;              // value read (as returned) or written
    const char* device = ""; // name() of the device that handled it
};

// Placeholder device for MMIO nobody has implemented yet: reads return zero,
// writes are dropped, every access is counted and optionally forwarded to a
// sink. Lets original code run while making every touched register visible.
class LoggingMmioStub final : public MmioDevice {
public:
    using Sink = std::function<void(const MmioEvent&)>;

    explicit LoggingMmioStub(std::string name = "unimplemented-mmio") : name_(std::move(name)) {}

    [[nodiscard]] const char* name() const noexcept override { return name_.c_str(); }
    U128 read(const MmioAccess& access) override;
    void write(const MmioAccess& access, U128 value) override;

    void setSink(Sink sink) { sink_ = std::move(sink); }
    [[nodiscard]] std::uint64_t readCount() const noexcept { return reads_; }
    [[nodiscard]] std::uint64_t writeCount() const noexcept { return writes_; }

private:
    std::string name_;
    Sink sink_;
    std::uint64_t reads_ = 0;
    std::uint64_t writes_ = 0;
};

// ---------------------------------------------------------------------------
// GuestMemory
// ---------------------------------------------------------------------------

class GuestMemory {
public:
    // Allocates and zeroes RDRAM and the scratchpad. All unclaimed MMIO goes to
    // an internal LoggingMmioStub (see defaultMmio()).
    GuestMemory();
    ~GuestMemory();
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;
    GuestMemory(GuestMemory&&) noexcept;
    GuestMemory& operator=(GuestMemory&&) noexcept;

    // --- Non-throwing accessors (interpreter / JIT slow path) --------------
    // On fault, *out is left unchanged and nothing is written.
    AccessResult read8(std::uint32_t vaddr, std::uint8_t* out);
    AccessResult read16(std::uint32_t vaddr, std::uint16_t* out);
    AccessResult read32(std::uint32_t vaddr, std::uint32_t* out);
    AccessResult read64(std::uint32_t vaddr, std::uint64_t* out);
    AccessResult read128(std::uint32_t vaddr, U128* out);
    AccessResult write8(std::uint32_t vaddr, std::uint8_t value);
    AccessResult write16(std::uint32_t vaddr, std::uint16_t value);
    AccessResult write32(std::uint32_t vaddr, std::uint32_t value);
    AccessResult write64(std::uint32_t vaddr, std::uint64_t value);
    AccessResult write128(std::uint32_t vaddr, U128 value);

    // --- Throwing convenience accessors (tests, loaders, HLE code) ---------
    std::uint8_t load8(std::uint32_t vaddr);
    std::uint16_t load16(std::uint32_t vaddr);
    std::uint32_t load32(std::uint32_t vaddr);
    std::uint64_t load64(std::uint32_t vaddr);
    U128 load128(std::uint32_t vaddr);
    void store8(std::uint32_t vaddr, std::uint8_t value);
    void store16(std::uint32_t vaddr, std::uint16_t value);
    void store32(std::uint32_t vaddr, std::uint32_t value);
    void store64(std::uint32_t vaddr, std::uint64_t value);
    void store128(std::uint32_t vaddr, U128 value);

    // --- Bulk copies (loaders, HLE). Byte-granular; the whole range must be
    // RAM (RDRAM or scratchpad) and translate contiguously, otherwise nothing
    // is copied and GuestMemoryFault is thrown. MMIO is rejected.
    void writeBytes(std::uint32_t vaddr, std::span<const std::uint8_t> src);
    void readBytes(std::uint32_t vaddr, std::span<std::uint8_t> dst);
    void fill(std::uint32_t vaddr, std::uint32_t length, std::uint8_t value);

    // Host pointer to `size` bytes of RAM at vaddr, or nullptr when the range is
    // not entirely RDRAM/scratchpad in one region. For the JIT fast path and
    // HLE services. Valid while this GuestMemory lives (never reallocated).
    [[nodiscard]] std::uint8_t* hostPointer(std::uint32_t vaddr, std::uint32_t size) noexcept;

    [[nodiscard]] std::span<std::uint8_t> rdram() noexcept { return {rdram_.get(), kRdramSize}; }
    [[nodiscard]] std::span<const std::uint8_t> rdram() const noexcept { return {rdram_.get(), kRdramSize}; }
    [[nodiscard]] std::span<std::uint8_t> scratchpad() noexcept { return {scratchpad_.get(), kScratchpadSize}; }
    [[nodiscard]] std::span<const std::uint8_t> scratchpad() const noexcept
    {
        return {scratchpad_.get(), kScratchpadSize};
    }

    // Zeroes RDRAM and the scratchpad. MMIO mappings are kept.
    void clear() noexcept;

    // --- MMIO ---------------------------------------------------------------
    // Claims physical [paddr, paddr + length) for `device`. The range must lie
    // inside the MMIO window and must not overlap an existing mapping
    // (std::invalid_argument otherwise). GuestMemory shares ownership.
    void mapMmio(std::uint32_t paddr, std::uint32_t length, std::shared_ptr<MmioDevice> device);
    // Removes the mapping that starts exactly at paddr. Returns false if none.
    bool unmapMmio(std::uint32_t paddr);
    // Device for a physical address (the default stub when unclaimed).
    [[nodiscard]] MmioDevice& mmioDeviceAt(std::uint32_t paddr) noexcept;
    [[nodiscard]] LoggingMmioStub& defaultMmio() noexcept { return *defaultMmio_; }

private:
    struct MmioMapping {
        std::uint32_t base;
        std::uint32_t end; // exclusive
        std::shared_ptr<MmioDevice> device;
    };

    template <typename T>
    AccessResult readT(std::uint32_t vaddr, T* out);
    template <typename T>
    AccessResult writeT(std::uint32_t vaddr, const T& value);
    // Resolves a RAM range, or returns nullptr.
    std::uint8_t* ramRange(std::uint32_t vaddr, std::uint32_t size) noexcept;

    std::unique_ptr<std::uint8_t[]> rdram_;
    std::unique_ptr<std::uint8_t[]> scratchpad_;
    std::vector<MmioMapping> mmio_; // sorted by base, non-overlapping
    std::shared_ptr<LoggingMmioStub> defaultMmio_;
};

// ---------------------------------------------------------------------------
// Segment loading (format-neutral; see elf_loader.hpp for ELF files)
// ---------------------------------------------------------------------------

struct SegmentImage {
    std::uint32_t vaddr = 0;
    std::span<const std::uint8_t> bytes; // file image (filesz bytes)
    std::uint32_t memsz = 0;             // >= bytes.size(); the tail is zero-filled
};

// Validates every segment (memsz >= filesz, no 32-bit wrap, whole range is RAM
// and contiguous) before writing anything, then copies and zero-fills. Throws
// std::invalid_argument / GuestMemoryFault without modifying memory on error.
void loadSegments(GuestMemory& memory, std::span<const SegmentImage> segments);

} // namespace p3fes::runtime
