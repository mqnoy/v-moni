#pragma once

#include <string_view>

namespace vmoni {

/// Returns the semantic version string of v-moni (e.g., "0.2.0").
[[nodiscard]] std::string_view version() noexcept;

} // namespace vmoni
