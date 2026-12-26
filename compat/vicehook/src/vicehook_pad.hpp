#pragma once

#include <vicehook/main.h>

namespace vise::compat {

bool read_vicehook_pad(VhPad& pad) noexcept;
void stop_vicehook_pad() noexcept;
int vicehook_pad_kind() noexcept;
void block_vicehook_pad_navigation(bool block) noexcept;
void set_vicehook_pad_suppress_mask(uint16_t mask) noexcept;

} // namespace vise::compat
