#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace kmcontrol::sstv::detail {

inline constexpr double red_luma = 0.299;
inline constexpr double green_luma = 0.587;
inline constexpr double blue_luma = 0.114;
inline constexpr double luma_scale = 219.0 / 255;
inline constexpr double chroma_scale = 224.0 / 255;
inline constexpr double red_difference = 2 * (1 - red_luma);
inline constexpr double blue_difference = 2 * (1 - blue_luma);
inline constexpr std::uint8_t neutral_chroma = 128;

inline std::uint8_t color_byte(double value) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 255.0)));
}

// BT.601 studio-range Y, R-Y, B-Y, as specified by N7CXI for Robot colour.
inline std::array<std::uint8_t, 3> rgb_to_robot(double red, double green, double blue) {
    const double y = red_luma * red + green_luma * green + blue_luma * blue;
    return {color_byte(16 + luma_scale * y),
            color_byte(neutral_chroma + chroma_scale * (red - y) / red_difference),
            color_byte(neutral_chroma + chroma_scale * (blue - y) / blue_difference)};
}

inline std::array<std::uint8_t, 3> robot_to_rgb(double y, double cr, double cb) {
    const double luminance = (y - 16) / luma_scale;
    const double red = luminance + red_difference * (cr - neutral_chroma) / chroma_scale;
    const double blue = luminance + blue_difference * (cb - neutral_chroma) / chroma_scale;
    const double green = (luminance - red_luma * red - blue_luma * blue) / green_luma;
    return {color_byte(red), color_byte(green), color_byte(blue)};
}

}
