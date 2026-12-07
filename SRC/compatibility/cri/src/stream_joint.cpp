#include "p3fes/cri/stream_joint.hpp"

namespace p3fes::cri {

namespace {

StreamJoint::Error badLane(unsigned lane)
{
    return "cri stream joint: invalid lane " + std::to_string(lane) + " (CRI error function: \"-3\")";
}

} // namespace

UnifiedJoint::UnifiedJoint(std::uint8_t mode, std::int32_t workSize) : mode_(mode)
{
    // 0x7AC0: node count = work size / 16, rounded towards zero.
    const std::int32_t n = workSize / 16;
    nodes_.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
    reset();
}

std::array<std::uint32_t, 4> UnifiedJoint::uuid() const
{
    // .data 0xC940 of CRI_ADXI.IRX.
    return {0x2E534FA3u, 0x11D2AF97u, 0x600027A5u, 0xBC489408u};
}

void UnifiedJoint::reset()
{
    // 0x7DD0: every node on the free list in order, all lanes empty. The original writes node 0
    // even with an empty pool; here an empty pool simply has no free node.
    const auto n = static_cast<std::int32_t>(nodes_.size());
    for (std::int32_t i = 0; i < n; ++i) nodes_[static_cast<std::size_t>(i)] = {i + 1 < n ? i + 1 : kNone, {}};
    free_ = n > 0 ? 0 : kNone;
    lanes_.fill(kNone);
}

std::size_t UnifiedJoint::freeNodes() const noexcept
{
    std::size_t c = 0;
    for (auto i = free_; i != kNone; i = nodes_[static_cast<std::size_t>(i)].next) ++c;
    return c;
}

std::int32_t UnifiedJoint::takeNode()
{
    const auto i = free_;
    if (i != kNone) free_ = nodes_[static_cast<std::size_t>(i)].next;
    return i;
}

StreamJoint::Error UnifiedJoint::getChunk(unsigned lane, std::int32_t bytes, Chunk& out)
{
    // 0x800C
    out = {};
    if (lane >= kLanes) return badLane(lane);
    const auto head = lanes_[lane];
    if (head == kNone) return std::nullopt;
    auto& node = nodes_[static_cast<std::size_t>(head)];
    if (!(bytes < node.chunk.size)) {
        out = node.chunk;
        lanes_[lane] = node.next;
        node.next = free_;
        free_ = head;
        return std::nullopt;
    }
    if (mode_ != 1) return std::nullopt;
    // 0x8790: split into the first `bytes` and the rest.
    out = {node.chunk.address, bytes};
    node.chunk.size -= bytes;
    node.chunk.address = node.chunk.size == 0 ? 0 : out.address + static_cast<std::uint32_t>(bytes);
    return std::nullopt;
}

StreamJoint::Error UnifiedJoint::ungetChunk(unsigned lane, Chunk chunk)
{
    // 0x8360
    if (lane >= kLanes) return badLane(lane);
    if (chunk.size <= 0 || chunk.address == 0) return std::nullopt;
    const auto head = lanes_[lane];
    if (mode_ == 1 && head != kNone) {
        auto& h = nodes_[static_cast<std::size_t>(head)].chunk;
        if (chunk.address + static_cast<std::uint32_t>(chunk.size) == h.address) {
            h.address = chunk.address;
            h.size += chunk.size;
            return std::nullopt;
        }
    }
    const auto n = takeNode();
    if (n == kNone) return "cri stream joint: no free node for unget (CRI error function: \"-3\")";
    nodes_[static_cast<std::size_t>(n)] = {head, chunk};
    lanes_[lane] = n;
    return std::nullopt;
}

StreamJoint::Error UnifiedJoint::putChunk(unsigned lane, Chunk chunk)
{
    // 0x81B4
    if (lane >= kLanes) return badLane(lane);
    if (chunk.size <= 0 || chunk.address == 0) return std::nullopt;
    std::int32_t tail = kNone;
    for (auto i = lanes_[lane]; i != kNone; i = nodes_[static_cast<std::size_t>(i)].next) tail = i;
    if (mode_ == 1 && tail != kNone) {
        auto& t = nodes_[static_cast<std::size_t>(tail)].chunk;
        if (t.address + static_cast<std::uint32_t>(t.size) == chunk.address) {
            t.size += chunk.size;
            return std::nullopt;
        }
    }
    const auto n = takeNode();
    if (n == kNone) return "cri stream joint: no free node for put (CRI error function: \"-3\")";
    nodes_[static_cast<std::size_t>(n)] = {kNone, chunk};
    if (tail == kNone)
        lanes_[lane] = n;
    else
        nodes_[static_cast<std::size_t>(tail)].next = n;
    return std::nullopt;
}

StreamJoint::Error UnifiedJoint::numData(unsigned lane, std::int32_t& bytes) const
{
    // 0x7EF0
    bytes = 0;
    if (lane >= kLanes) return badLane(lane);
    for (auto i = lanes_[lane]; i != kNone; i = nodes_[static_cast<std::size_t>(i)].next)
        bytes += nodes_[static_cast<std::size_t>(i)].chunk.size;
    return std::nullopt;
}

StreamJoint::Error UnifiedJoint::isGetChunk(unsigned lane, std::int32_t bytes, std::int32_t& available,
                                            bool& result) const
{
    // 0x850C: the size of the first chunk; mode 1 asks for at least `bytes`, others for exactly.
    available = 0;
    result = false;
    if (lane >= kLanes) return badLane(lane);
    const auto head = lanes_[lane];
    if (head == kNone) return std::nullopt;
    available = nodes_[static_cast<std::size_t>(head)].chunk.size;
    result = mode_ == 1 ? !(available < bytes) : available == bytes;
    return std::nullopt;
}

std::uint32_t StreamJoints::createUnified(std::uint8_t mode, std::int32_t workSize)
{
    for (unsigned i = 0; i < kUnifiedSlots; ++i) {
        if (unified_[i]) continue;
        unified_[i] = std::make_unique<UnifiedJoint>(mode, workSize);
        return kUnifiedHandleBase + i * kUnifiedHandleStride;
    }
    return 0;
}

namespace {

std::optional<unsigned> unifiedSlot(std::uint32_t handle)
{
    if (handle < StreamJoints::kUnifiedHandleBase) return std::nullopt;
    const auto off = handle - StreamJoints::kUnifiedHandleBase;
    if (off % StreamJoints::kUnifiedHandleStride != 0) return std::nullopt;
    const auto slot = off / StreamJoints::kUnifiedHandleStride;
    if (slot >= StreamJoints::kUnifiedSlots) return std::nullopt;
    return slot;
}

} // namespace

bool StreamJoints::destroy(std::uint32_t handle)
{
    const auto slot = unifiedSlot(handle);
    if (!slot || !unified_[*slot]) return false;
    unified_[*slot].reset();
    return true;
}

StreamJoint* StreamJoints::find(std::uint32_t handle) const
{
    const auto slot = unifiedSlot(handle);
    return slot ? unified_[*slot].get() : nullptr;
}

} // namespace p3fes::cri
