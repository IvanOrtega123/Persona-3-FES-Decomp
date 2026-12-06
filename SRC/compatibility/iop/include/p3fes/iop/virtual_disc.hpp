// Read-only view of the extracted disc filesystem, addressed with PS2 device paths
// (docs/iop-hle.md). "cdrom0:\LIB31\PADMAN.IRX;1" resolves to <root>/LIB31/PADMAN.IRX.
//
// ISO 9660 names are upper case and the extractor keeps them, but the lookup is case-insensitive
// so a host filesystem that changed case still works. The ";1" version suffix is dropped.
// Only the cdrom0:/cdrom: devices are served; anything else (rom0:, host0:, mc0:) is not a disc
// path and resolves to nothing. The disc root is never written to.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::iop {

class VirtualDisc {
public:
    VirtualDisc() = default; // no disc: every lookup fails
    explicit VirtualDisc(std::filesystem::path root);

    [[nodiscard]] bool present() const noexcept { return !root_.empty(); }

    // "cdrom0:\A\B.IRX;1" -> "A/B.IRX" (upper case, no version), or nullopt for other devices.
    [[nodiscard]] static std::optional<std::string> discRelativePath(std::string_view devicePath);

    [[nodiscard]] std::optional<std::filesystem::path> resolve(std::string_view devicePath) const;
    [[nodiscard]] std::optional<std::vector<std::uint8_t>> read(std::string_view devicePath) const;

private:
    std::filesystem::path root_;
};

} // namespace p3fes::iop
