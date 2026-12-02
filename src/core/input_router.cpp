#include "core/input_router.hpp"

#include <algorithm>
#include <cmath>

namespace vmoni {

NormalizedPoint InputRouter::map_to_normalized(const ViewportRect &viewport, float mouse_x, float mouse_y) noexcept {
    if (!viewport.is_valid() || !std::isfinite(viewport.x) || !std::isfinite(viewport.y) ||
        !std::isfinite(viewport.width) || !std::isfinite(viewport.height) || !std::isfinite(mouse_x) ||
        !std::isfinite(mouse_y)) {
        return NormalizedPoint{.x = 0.0f, .y = 0.0f, .inside = false};
    }

    const float raw_x = (mouse_x - viewport.x) / viewport.width;
    const float raw_y = (mouse_y - viewport.y) / viewport.height;
    const bool inside = (raw_x >= 0.0f && raw_x <= 1.0f && raw_y >= 0.0f && raw_y <= 1.0f);

    return NormalizedPoint{
        .x = std::clamp(raw_x, 0.0f, 1.0f),
        .y = std::clamp(raw_y, 0.0f, 1.0f),
        .inside = inside,
    };
}

bool InputRouter::is_escape_hotkey(uint16_t modifiers) noexcept {
    const bool right_ctrl = (modifiers & KeyModifier::kRightCtrl) != 0;
    const bool any_alt = (modifiers & (KeyModifier::kLeftAlt | KeyModifier::kRightAlt)) != 0;
    return right_ctrl && any_alt;
}

bool InputRouter::is_escape_hotkey(const KeyEvent &event) noexcept {
    return event.pressed && is_escape_hotkey(event.modifiers);
}

void InputRouter::set_pointer_lock(bool locked) noexcept { pointer_locked_ = locked; }

bool InputRouter::is_pointer_locked() const noexcept { return pointer_locked_; }

bool InputRouter::toggle_pointer_lock() noexcept {
    pointer_locked_ = !pointer_locked_;
    return pointer_locked_;
}

std::optional<MouseMoveEvent> InputRouter::route_mouse_move(const ViewportRect &viewport, float mouse_x, float mouse_y,
                                                            float rel_dx, float rel_dy, bool allow_outside) noexcept {
    if (pointer_locked_) {
        return MouseMoveEvent{
            .norm_x = last_norm_x_,
            .norm_y = last_norm_y_,
            .rel_dx = rel_dx,
            .rel_dy = rel_dy,
            .relative_mode = true,
        };
    }

    if (!viewport.is_valid()) {
        return std::nullopt;
    }

    const NormalizedPoint pt = map_to_normalized(viewport, mouse_x, mouse_y);
    if (!pt.inside && !allow_outside) {
        return std::nullopt;
    }

    last_norm_x_ = pt.x;
    last_norm_y_ = pt.y;

    return MouseMoveEvent{
        .norm_x = pt.x,
        .norm_y = pt.y,
        .rel_dx = rel_dx,
        .rel_dy = rel_dy,
        .relative_mode = false,
    };
}

std::optional<MouseButtonEvent> InputRouter::route_mouse_button(const ViewportRect &viewport, uint8_t button,
                                                                bool pressed, float mouse_x, float mouse_y) noexcept {
    if (pointer_locked_) {
        return MouseButtonEvent{
            .button = button,
            .pressed = pressed,
            .norm_x = last_norm_x_,
            .norm_y = last_norm_y_,
        };
    }

    if (!viewport.is_valid()) {
        return std::nullopt;
    }

    const NormalizedPoint pt = map_to_normalized(viewport, mouse_x, mouse_y);
    // Do not start a press outside the viewport, but always forward releases
    // (clamped to viewport bounds) so mouse buttons cannot get stuck.
    if (pressed && !pt.inside) {
        return std::nullopt;
    }

    last_norm_x_ = pt.x;
    last_norm_y_ = pt.y;

    return MouseButtonEvent{
        .button = button,
        .pressed = pressed,
        .norm_x = pt.x,
        .norm_y = pt.y,
    };
}

MouseWheelEvent InputRouter::route_mouse_wheel(float dx, float dy) const noexcept {
    return MouseWheelEvent{.dx = dx, .dy = dy};
}

KeyRouteResult InputRouter::route_key(const KeyEvent &event) noexcept {
    if (is_escape_hotkey(event)) {
        pointer_locked_ = false;
        return KeyRouteResult{
            .event = std::nullopt,
            .escape_triggered = true,
        };
    }

    return KeyRouteResult{
        .event = event,
        .escape_triggered = false,
    };
}

} // namespace vmoni
