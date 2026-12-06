// Bounded random-access byte sources used by every offline tool.
//
// All reads are range-checked: a read that would run past the end of the
// source throws IoError instead of touching memory it does not own.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace p3fes::io {

// Raised when a read cannot be satisfied (out of range, short read, open failure).
class IoError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Raised when input bytes do not match the structure a parser expects.
class FormatError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// True when [offset, offset + length) lies inside [0, total) without overflow.
[[nodiscard]] constexpr bool rangeFits(std::uint64_t offset, std::uint64_t length,
                                       std::uint64_t total) noexcept
{
    return length <= total && offset <= total - length;
}

class ByteSource {
public:
    virtual ~ByteSource() = default;

    [[nodiscard]] virtual std::uint64_t size() const = 0;

    // Fills dst completely from offset, or throws IoError.
    virtual void read(std::uint64_t offset, std::span<std::uint8_t> dst) const = 0;

    [[nodiscard]] std::vector<std::uint8_t> readVector(std::uint64_t offset,
                                                       std::size_t length) const;
};

// Owns a byte buffer. Used by tests and for small in-memory resources.
class MemorySource final : public ByteSource {
public:
    explicit MemorySource(std::vector<std::uint8_t> data) : data_(std::move(data)) {}

    [[nodiscard]] std::uint64_t size() const override { return data_.size(); }
    void read(std::uint64_t offset, std::span<std::uint8_t> dst) const override;

private:
    std::vector<std::uint8_t> data_;
};

// Read-only view of a file on disk. Not thread-safe (one stream per instance).
class FileSource final : public ByteSource {
public:
    explicit FileSource(const std::filesystem::path& path);

    [[nodiscard]] std::uint64_t size() const override { return size_; }
    void read(std::uint64_t offset, std::span<std::uint8_t> dst) const override;

private:
    mutable std::ifstream stream_;
    std::uint64_t size_ = 0;
    std::string label_;
};

// A window [base, base + length) of another source. The parent must outlive it.
class SubSource final : public ByteSource {
public:
    SubSource(const ByteSource& parent, std::uint64_t base, std::uint64_t length);

    [[nodiscard]] std::uint64_t size() const override { return length_; }
    void read(std::uint64_t offset, std::span<std::uint8_t> dst) const override;

private:
    const ByteSource* parent_;
    std::uint64_t base_;
    std::uint64_t length_;
};

// Endian helpers over a span; they throw FormatError when the field is out of range.
[[nodiscard]] std::uint16_t loadLe16(std::span<const std::uint8_t> b, std::size_t at);
[[nodiscard]] std::uint32_t loadLe32(std::span<const std::uint8_t> b, std::size_t at);
[[nodiscard]] std::uint16_t loadBe16(std::span<const std::uint8_t> b, std::size_t at);
[[nodiscard]] std::uint32_t loadBe32(std::span<const std::uint8_t> b, std::size_t at);

} // namespace p3fes::io
