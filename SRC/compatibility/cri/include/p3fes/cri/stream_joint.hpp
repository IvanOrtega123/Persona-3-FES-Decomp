// Native IOP stream joints, CRI's chunk queues (docs/cri-adx-replacement.md). A stream joint
// passes chunks of memory {address, size} between producer and consumer on numbered lanes (0-3;
// CRI uses lane 0 for free space and lane 1 for data). The game's EE code creates and uses the IOP
// ones remotely through SJX (DTX functions 0x20-0x2A); CRI's own IOP code moves data through them.
//
// The chunk addresses are IOP memory addresses; this model only does the bookkeeping, it never
// touches the memory the chunks describe.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace p3fes::cri {

struct Chunk {
    std::uint32_t address = 0;
    std::int32_t size = 0; // signed, like CRI's
};

class StreamJoint {
public:
    using Error = std::optional<std::string>;
    static constexpr unsigned kLanes = 4;

    virtual ~StreamJoint() = default;
    virtual std::array<std::uint32_t, 4> uuid() const = 0;
    virtual void reset() = 0;
    // An invalid lane or a full node pool is an error (CRI calls the joint's error function, by
    // default a print; native code stops instead: see the document).
    virtual Error getChunk(unsigned lane, std::int32_t bytes, Chunk& out) = 0;
    virtual Error ungetChunk(unsigned lane, Chunk chunk) = 0; // to the front of the lane
    virtual Error putChunk(unsigned lane, Chunk chunk) = 0;   // to the back of the lane
    virtual Error numData(unsigned lane, std::int32_t& bytes) const = 0;
    virtual Error isGetChunk(unsigned lane, std::int32_t bytes, std::int32_t& available, bool& result) const = 0;
};

// SJUNI (CRI_ADXI 0x7A68 create, vtable .data 0xD530): chunk lists in a node pool of
// work-size / 16 nodes. Mode 1 splits chunks on get and merges adjacent chunks on put/unget;
// other modes hand out only whole chunks.
class UnifiedJoint final : public StreamJoint {
public:
    UnifiedJoint(std::uint8_t mode, std::int32_t workSize);

    std::array<std::uint32_t, 4> uuid() const override;
    void reset() override;
    Error getChunk(unsigned lane, std::int32_t bytes, Chunk& out) override;
    Error ungetChunk(unsigned lane, Chunk chunk) override;
    Error putChunk(unsigned lane, Chunk chunk) override;
    Error numData(unsigned lane, std::int32_t& bytes) const override;
    Error isGetChunk(unsigned lane, std::int32_t bytes, std::int32_t& available, bool& result) const override;

    [[nodiscard]] std::uint8_t mode() const noexcept { return mode_; }
    [[nodiscard]] std::size_t freeNodes() const noexcept;

private:
    static constexpr std::int32_t kNone = -1;
    struct Node {
        std::int32_t next = kNone;
        Chunk chunk;
    };
    std::int32_t takeNode();

    std::uint8_t mode_;
    std::vector<Node> nodes_;
    std::int32_t free_ = kNone;
    std::array<std::int32_t, kLanes> lanes_{};
};

// The IOP stream joints by the handle the EE holds (the original hands out IOP addresses of its
// object tables; here handles are stand-ins, see kUnifiedHandleBase).
class StreamJoints {
public:
    static constexpr unsigned kUnifiedSlots = 64;              // .bss 0x14590, 0x30 per object
    static constexpr std::uint32_t kUnifiedHandleBase = 0x00E00000; // outside IOP RAM on purpose
    static constexpr std::uint32_t kUnifiedHandleStride = 0x30;

    // 0 when all slots are used, like the original.
    std::uint32_t createUnified(std::uint8_t mode, std::int32_t workSize);
    // false for a handle that names no joint.
    bool destroy(std::uint32_t handle);
    [[nodiscard]] StreamJoint* find(std::uint32_t handle) const;

private:
    std::array<std::unique_ptr<UnifiedJoint>, kUnifiedSlots> unified_{};
};

} // namespace p3fes::cri
