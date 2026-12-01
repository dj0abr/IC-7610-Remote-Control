#pragma once

#include "sstv.hpp"

namespace kmcontrol::sstv::detail {

inline constexpr double pi = 3.14159265358979323846;
inline constexpr double sync_hz = 1200;
inline constexpr double black_hz = 1500;
inline constexpr double white_hz = 2300;
inline constexpr double leader_hz = 1900;
inline constexpr std::int64_t vis_bit_us = 30000;
inline constexpr std::int64_t vis_data_us = 10 * vis_bit_us;
inline constexpr std::int64_t robot_separator_us = 4500;
inline constexpr std::int64_t robot_chroma_porch_us = 1500;

struct Timing {
    unsigned vis;
    std::int64_t line_us;
    std::int64_t scan_us;
    std::int64_t sync_start_us;
    std::int64_t sync_us;
    std::array<std::int64_t, 3> color_start_us; // R, G, B or Y, R-Y, B-Y.
    std::int64_t initial_sync_us;
    std::int64_t chroma_scan_us = 0;
    bool alternating_chroma = false;
    unsigned rows = height;
};

// N7CXI, Proposal for SSTV Mode Specifications, Dayton 2000.
inline constexpr Timing timing(Mode mode) {
    if (mode == Mode::robot_36 || mode == Mode::robot_72) {
        const bool alternating = mode == Mode::robot_36;
        constexpr std::int64_t sync = 9000;
        constexpr auto y = sync + 3000;
        constexpr auto gap = robot_separator_us + robot_chroma_porch_us;
        const std::int64_t scan = alternating ? 88000 : 138000;
        const std::int64_t chroma = alternating ? 44000 : 69000;
        const auto red = y + scan + gap;
        const auto blue = alternating ? red : red + chroma + gap;
        return {alternating ? 8u : 12u, blue + chroma, scan, 0, sync, {y, red, blue}, 0,
                chroma, alternating, image_height(mode)};
    }
    if (mode == Mode::martin_m1 || mode == Mode::martin_m2) {
        const bool fast = mode == Mode::martin_m2;
        constexpr std::int64_t sync = 4862;
        constexpr std::int64_t porch = 572;
        const std::int64_t scan = fast ? 73216 : 146432;
        const auto green = sync + porch;
        const auto blue = green + scan + porch;
        const auto red = blue + scan + porch;
        return {fast ? 40u : 44u, red + scan + porch, scan, 0, sync, {red, green, blue}, 0};
    }
    constexpr std::int64_t sync = 9000;
    constexpr std::int64_t porch = 1500;
    const bool fast = mode == Mode::scottie_2;
    const std::int64_t scan = fast ? 88064 : 138240;
    constexpr auto green = porch;
    const auto blue = green + scan + porch;
    const auto sync_start = blue + scan;
    const auto red = sync_start + sync + porch;
    return {fast ? 56u : 60u, red + scan, scan, sync_start, sync, {red, green, blue}, sync};
}

inline constexpr double samples(double microseconds) {
    return microseconds * sample_rate / 1000000.0;
}

}
