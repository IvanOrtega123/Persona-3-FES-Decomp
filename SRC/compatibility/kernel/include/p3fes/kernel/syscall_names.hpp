// EE kernel syscall numbers -> names (documentation and logging only; no behaviour).
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace p3fes::kernel {

// Name for an EE kernel syscall number as passed in $v1, or nullopt when the number is unknown.
std::optional<std::string_view> syscallName(std::int32_t number) noexcept;
std::size_t syscallNameCount() noexcept;

} // namespace p3fes::kernel
