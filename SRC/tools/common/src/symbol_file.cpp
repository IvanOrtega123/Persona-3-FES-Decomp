#include "p3fes/symbols/symbol_file.hpp"

#include <cstdio>
#include <fstream>
#include <regex>
#include <stdexcept>

namespace p3fes::symbols {

SymbolTable SymbolTable::load(const std::filesystem::path& path)
{
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    SymbolTable table;
    const std::regex line(R"(^\s*([A-Za-z_.$][\w.$]*)\s*=\s*0x([0-9A-Fa-f]+)\s*;)");
    std::string text;
    while (std::getline(in, text)) {
        std::smatch m;
        if (std::regex_search(text, m, line)) {
            table.add(static_cast<std::uint32_t>(std::stoul(m[2].str(), nullptr, 16)), m[1].str());
        }
    }
    return table;
}

const std::string* SymbolTable::exact(std::uint32_t address) const
{
    const auto it = byAddress_.find(address);
    return it == byAddress_.end() ? nullptr : &it->second;
}

std::optional<std::pair<const std::string*, std::uint32_t>> SymbolTable::containing(std::uint32_t address) const
{
    auto it = byAddress_.upper_bound(address);
    if (it == byAddress_.begin()) return std::nullopt;
    --it;
    return std::make_pair(&it->second, address - it->first);
}

std::string SymbolTable::describe(std::uint32_t address) const
{
    char buf[32];
    if (const auto c = containing(address)) {
        if (c->second == 0) return *c->first;
        std::snprintf(buf, sizeof buf, "+0x%X", c->second);
        return *c->first + buf;
    }
    std::snprintf(buf, sizeof buf, "0x%08X", address);
    return buf;
}

} // namespace p3fes::symbols
