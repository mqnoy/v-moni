#pragma once

#include "platform/interfaces.hpp"

#include <cstdint>
#include <optional>

namespace vmoni {

struct ViewportRect {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;

    [[nodiscard]] constexpr bool is_valid() const noexcept { return width > 0.0f && height > 0.0f; }
};

struct NormalizedPoint {
    float x = 0.0f;
    float y = 0.0f;
    bool inside = false;
};

namespace KeyModifier {
inline constexpr uint16_t kNone = 0x0000;
inline constexpr uint16_t kLeftShift = 0x0001;
inline constexpr uint16_t kRightShift = 0x0002;
inline constexpr uint16_t kLeftCtrl = 0x0004;
inline constexpr uint16_t kRightCtrl = 0x0008;
inline constexpr uint16_t kLeftAlt = 0x0010;
inline constexpr uint16_t kRightAlt = 0x0020;
inline constexpr uint16_t kLeftGui = 0x0040;
inline constexpr uint16_t kRightGui = 0x0080;
} // namespace KeyModifier

struct KeyRouteResult {
    std::optional<KeyEvent> event;
    bool escape_triggered = false;
};

class InputRouter {
  public:
    [[nodiscard]] static NormalizedPoint map_to_normalized(const ViewportRect &viewport, float mouse_x,
                                                           float mouse_y) noexcept;

    [[nodiscard]] static bool is_escape_hotkey(uint16_t modifiers) noexcept;
    [[nodiscard]] static bool is_escape_hotkey(const KeyEvent &event) noexcept;

    void set_pointer_lock(bool locked) noexcept;
    [[nodiscard]] bool is_pointer_locked() const noexcept;
    bool toggle_pointer_lock() noexcept;

    [[nodiscard]] std::optional<MouseMoveEvent> route_mouse_move(const ViewportRect &viewport, float mouse_x,
                                                                 float mouse_y, float rel_dx = 0.0f,
                                                                 float rel_dy = 0.0f,
                                                                 bool allow_outside = false) noexcept;

    [[nodiscard]] std::optional<MouseButtonEvent> route_mouse_button(const ViewportRect &viewport, uint8_t button,
                                                                     bool pressed, float mouse_x,
                                                                     float mouse_y) noexcept;

    [[nodiscard]] MouseWheelEvent route_mouse_wheel(float dx, float dy) const noexcept;

    [[nodiscard]] KeyRouteResult route_key(const KeyEvent &event) noexcept;

  private:
    bool pointer_locked_ = false;
    float last_norm_x_ = 0.5f;
    float last_norm_y_ = 0.5f;
};

} // namespace vmoni
