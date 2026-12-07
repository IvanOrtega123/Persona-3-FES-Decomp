#include "p3fes/cri/sjx.hpp"

#include <cstdio>
#include <cstring>

namespace p3fes::cri {

namespace {

std::uint32_t word(const std::vector<std::uint8_t>& b, unsigned i)
{
    std::uint32_t v = 0;
    if (b.size() >= (i + 1) * 4u) std::memcpy(&v, b.data() + i * 4, 4);
    return v;
}

void put(std::vector<std::uint8_t>& b, unsigned i, std::uint32_t v)
{
    if (b.size() < (i + 1) * 4u) b.resize((i + 1) * 4u, 0);
    std::memcpy(b.data() + i * 4, &v, 4);
}

iop::RpcResult stop(std::string what) { return {iop::RpcStatus::Unimplemented, "cri sjx: " + std::move(what)}; }

std::string hex(std::uint32_t v)
{
    char t[16];
    std::snprintf(t, sizeof t, "0x%08X", v);
    return t;
}

iop::RpcResult result(const StreamJoint::Error& err)
{
    if (err) return stop(*err);
    return {};
}

} // namespace

SjxIop::SjxIop(DtxServer& dtx, StreamJoints& joints, std::function<void(const std::string&)> log)
    : joints_(joints), log_(std::move(log))
{
    dtx.setUserFunction(0x20, [](std::vector<std::uint8_t>&) {
        return stop("SJRBF create (IOP function 0x20) not replaced");
    });
    dtx.setUserFunction(0x21, [](std::vector<std::uint8_t>&) {
        return stop("SJMEM create (IOP function 0x21) not replaced");
    });
    // 0x8B5C: +0 mode, +4 work (IOP address), +8 work size -> +0 handle (0 when all 64 are used).
    dtx.setUserFunction(0x22, [this](std::vector<std::uint8_t>& b) {
        const auto mode = static_cast<std::uint8_t>(word(b, 0));
        const auto size = static_cast<std::int32_t>(word(b, 2));
        const auto h = joints_.createUnified(mode, size);
        if (log_)
            log_("cri sjx: SJUNI create mode " + std::to_string(mode) + ", work " + hex(word(b, 1)) + " size " +
                 std::to_string(size) + " -> " + hex(h));
        put(b, 0, h);
        return iop::RpcResult{};
    });

    // The method wrappers call through the object's function table without checking the handle;
    // a handle naming no joint stops here.
    auto method = [this](const std::vector<std::uint8_t>& b, const char*) { return joints_.find(word(b, 0)); };
    auto unknown = [](std::vector<std::uint8_t>& b, const char* name) {
        return stop(std::string(name) + " on unknown stream joint handle " + hex(word(b, 0)));
    };

    // 0x8B9C: destroy (+0x0C).
    dtx.setUserFunction(0x23, [this, unknown](std::vector<std::uint8_t>& b) {
        if (!joints_.destroy(word(b, 0))) return unknown(b, "destroy");
        return iop::RpcResult{};
    });
    // 0x8BD4: uuid (+0x10), 16 bytes back from +0.
    dtx.setUserFunction(0x24, [method, unknown](std::vector<std::uint8_t>& b) {
        auto* j = method(b, "uuid");
        if (!j) return unknown(b, "uuid");
        const auto u = j->uuid();
        for (unsigned i = 0; i < 4; ++i) put(b, i, u[i]);
        return iop::RpcResult{};
    });
    // 0x8C44: reset (+0x14).
    dtx.setUserFunction(0x25, [method, unknown](std::vector<std::uint8_t>& b) {
        auto* j = method(b, "reset");
        if (!j) return unknown(b, "reset");
        j->reset();
        return iop::RpcResult{};
    });
    // 0x8C7C: get chunk (+0x18): +4 lane, +8 bytes -> +0 address, +4 size.
    dtx.setUserFunction(0x26, [method, unknown](std::vector<std::uint8_t>& b) {
        auto* j = method(b, "get chunk");
        if (!j) return unknown(b, "get chunk");
        Chunk c;
        const auto err = j->getChunk(word(b, 1), static_cast<std::int32_t>(word(b, 2)), c);
        put(b, 0, c.address);
        put(b, 1, static_cast<std::uint32_t>(c.size));
        return result(err);
    });
    // 0x8CD4: unget chunk (+0x1C): +4 lane, +8 address, +0xC size.
    dtx.setUserFunction(0x27, [method, unknown](std::vector<std::uint8_t>& b) {
        auto* j = method(b, "unget chunk");
        if (!j) return unknown(b, "unget chunk");
        return result(j->ungetChunk(word(b, 1), {word(b, 2), static_cast<std::int32_t>(word(b, 3))}));
    });
    // 0x8D24: put chunk (+0x20): +4 lane, +8 address, +0xC size.
    dtx.setUserFunction(0x28, [method, unknown](std::vector<std::uint8_t>& b) {
        auto* j = method(b, "put chunk");
        if (!j) return unknown(b, "put chunk");
        return result(j->putChunk(word(b, 1), {word(b, 2), static_cast<std::int32_t>(word(b, 3))}));
    });
    // 0x8D74: data size (+0x24): +4 lane -> +0 bytes.
    dtx.setUserFunction(0x29, [method, unknown](std::vector<std::uint8_t>& b) {
        auto* j = method(b, "data size");
        if (!j) return unknown(b, "data size");
        std::int32_t n = 0;
        const auto err = j->numData(word(b, 1), n);
        put(b, 0, static_cast<std::uint32_t>(n));
        return result(err);
    });
    // 0x8DB8: is-get-chunk (+0x28): +4 lane, +8 bytes -> +0 result, +4 size of the first chunk.
    dtx.setUserFunction(0x2A, [method, unknown](std::vector<std::uint8_t>& b) {
        auto* j = method(b, "is-get-chunk");
        if (!j) return unknown(b, "is-get-chunk");
        std::int32_t avail = 0;
        bool ok = false;
        const auto err = j->isGetChunk(word(b, 1), static_cast<std::int32_t>(word(b, 2)), avail, ok);
        put(b, 0, ok ? 1u : 0u);
        put(b, 1, static_cast<std::uint32_t>(avail));
        return result(err);
    });
}

} // namespace p3fes::cri
