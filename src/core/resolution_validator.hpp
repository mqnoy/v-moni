#pragma once

#include "core/result.hpp"
#include "platform/interfaces.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vmoni {

struct ResolutionPreset {
    std::string name;
    std::string description;
    Resolution resolution;
};

class ResolutionValidator {
  public:
    static constexpr uint32_t kMinWidth = 320;
    static constexpr uint32_t kMaxWidth = 7680;
    static constexpr uint32_t kMinHeight = 240;
    static constexpr uint32_t kMaxHeight = 4320;
    static constexpr uint32_t kMinRefreshHz = 15;
    static constexpr uint32_t kMaxRefreshHz = 360;
    static constexpr float kMinScale = 0.5f;
    static constexpr float kMaxScale = 4.0f;

    [[nodiscard]] static Result<void> validate(const Resolution &resolution);
    [[nodiscard]] static Resolution clamp(const Resolution &resolution) noexcept;
    [[nodiscard]] static std::vector<ResolutionPreset> presets();
    [[nodiscard]] static std::optional<ResolutionPreset> find_preset(std::string_view name);
};

} // namespace vmoni
