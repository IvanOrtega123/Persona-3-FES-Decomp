// SHA-256 (FIPS 180-4) for provenance checksums. Not used for security.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

namespace p3fes::crypto {

class Sha256 {
public:
    using Digest = std::array<std::uint8_t, 32>;

    Sha256() { reset(); }

    void reset();
    void update(std::span<const std::uint8_t> data);
    [[nodiscard]] Digest finish();

    [[nodiscard]] static std::string toHex(const Digest& digest);
    [[nodiscard]] static Digest of(std::span<const std::uint8_t> data);

private:
    void compress(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t bufferLen_ = 0;
    std::uint64_t totalBytes_ = 0;
    bool finished_ = false;
};

} // namespace p3fes::crypto
