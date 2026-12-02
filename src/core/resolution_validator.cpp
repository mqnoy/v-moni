#include "core/resolution_validator.hpp"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace vmoni {

Result<void> ResolutionValidator::validate(const Resolution &resolution) {
    if (resolution.width < kMinWidth || resolution.width > kMaxWidth) {
        std::ostringstream oss;
        oss << "Width " << resolution.width << " out of supported range [" << kMinWidth << ", " << kMaxWidth << "]";
        return Result<void>::err(oss.str());
    }

    if (resolution.height < kMinHeight || resolution.height > kMaxHeight) {
        std::ostringstream oss;
        oss << "Height " << resolution.height << " out of supported range [" << kMinHeight << ", " << kMaxHeight << "]";
        return Result<void>::err(oss.str());
    }

    if ((resolution.width % 2U) != 0U) {
        return Result<void>::err("Width must be an even number");
    }

    if ((resolution.height % 2U) != 0U) {
        return Result<void>::err("Height must be an even number");
    }

    if (resolution.refresh_hz < kMinRefreshHz || resolution.refresh_hz > kMaxRefreshHz) {
        std::ostringstream oss;
        oss << "Refresh rate " << resolution.refresh_hz << " Hz out of supported range [" << kMinRefreshHz << ", "
            << kMaxRefreshHz << "]";
        return Result<void>::err(oss.str());
    }

    if (!std::isfinite(resolution.scale) || resolution.scale < kMinScale || resolution.scale > kMaxScale) {
        std::ostringstream oss;
        oss << "Scale " << resolution.scale << " out of supported range [" << kMinScale << ", " << kMaxScale << "]";
        return Result<void>::err(oss.str());
    }

    return Result<void>::ok();
}

Resolution ResolutionValidator::clamp(const Resolution &resolution) noexcept {
    Resolution out = resolution;
    out.width = std::clamp(out.width, kMinWidth, kMaxWidth);
    out.height = std::clamp(out.height, kMinHeight, kMaxHeight);

    // Ensure even dimensions without exceeding the maximum bounds.
    if ((out.width % 2U) != 0U) {
        out.width -= 1U;
    }
    if ((out.height % 2U) != 0U) {
        out.height -= 1U;
    }

    out.refresh_hz = std::clamp(out.refresh_hz, kMinRefreshHz, kMaxRefreshHz);
    if (!std::isfinite(out.scale)) {
        out.scale = 1.0f;
    } else {
        out.scale = std::clamp(out.scale, kMinScale, kMaxScale);
    }
    return out;
}

std::vector<ResolutionPreset> ResolutionValidator::presets() {
    return {
        ResolutionPreset{
            .name = "1080p60",
            .description = "Full HD 1920x1080 @ 60Hz",
            .resolution = Resolution{.width = 1920, .height = 1080, .refresh_hz = 60, .scale = 1.0f},
        },
        ResolutionPreset{
            .name = "1440p120",
            .description = "QHD 2560x1440 @ 120Hz",
            .resolution = Resolution{.width = 2560, .height = 1440, .refresh_hz = 120, .scale = 1.0f},
        },
        ResolutionPreset{
            .name = "4K60",
            .description = "Ultra HD 3840x2160 @ 60Hz",
            .resolution = Resolution{.width = 3840, .height = 2160, .refresh_hz = 60, .scale = 1.0f},
        },
        ResolutionPreset{
            .name = "Ultrawide",
            .description = "UWQHD 3440x1440 @ 120Hz",
            .resolution = Resolution{.width = 3440, .height = 1440, .refresh_hz = 120, .scale = 1.0f},
        },
    };
}

std::optional<ResolutionPreset> ResolutionValidator::find_preset(std::string_view name) {
    for (const auto &preset : presets()) {
        if (preset.name == name) {
            return preset;
        }
    }
    return std::nullopt;
}

} // namespace vmoni
