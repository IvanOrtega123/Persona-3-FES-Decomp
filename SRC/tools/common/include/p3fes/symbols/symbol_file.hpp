// Reader for splat-style symbol files (`name = 0xADDR; // comment`), e.g.
// config/symbol_addrs_sles55354.txt. Used by tools for labelling output only.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace p3fes::symbols {

class SymbolTable {
public:
    // Throws std::runtime_error if the file cannot be opened. Lines that do not match are skipped.
    static SymbolTable load(const std::filesystem::path& path);

    void add(std::uint32_t address, std::string name) { byAddress_.insert_or_assign(address, std::move(name)); }
    [[nodiscard]] const std::string* exact(std::uint32_t address) const;
    // The nearest symbol at or below `address`, with the offset from it.
    [[nodiscard]] std::optional<std::pair<const std::string*, std::uint32_t>> containing(std::uint32_t address) const;
    // "name" or "name+0xOFF"; hex address when no symbol is at or below it.
    [[nodiscard]] std::string describe(std::uint32_t address) const;
    [[nodiscard]] std::size_t size() const noexcept { return byAddress_.size(); }
    [[nodiscard]] const std::map<std::uint32_t, std::string>& all() const noexcept { return byAddress_; }

private:
    std::map<std::uint32_t, std::string> byAddress_;
};

} // namespace p3fes::symbols
