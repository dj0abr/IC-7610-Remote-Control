// Adapted from QO100_TRX2, decoder/rtty/encoder.cpp.
#include "rtty.hpp"
#include "ita2.hpp"

#include <cmath>
#include <deque>
#include <stdexcept>
#include <utility>
#include <vector>

namespace kmcontrol::rtty {
using namespace detail;

namespace {
constexpr unsigned tx_bit_samples = tx_sample_rate * 22 / 1000;
constexpr unsigned start_and_data_samples = (1 + data_bits) * tx_bit_samples;
constexpr unsigned frame_samples = start_and_data_samples + 3 * tx_bit_samples / 2;
constexpr std::string_view letters_text{letters.data(), letters.size()};
constexpr std::string_view figures_text{figures.data(), figures.size()};

std::string normalize_text(std::string_view text) {
    constexpr std::pair<std::string_view, std::string_view> replacements[]{
        {"Ä", "AE"}, {"ä", "AE"}, {"Ö", "OE"}, {"ö", "OE"},
        {"Ü", "UE"}, {"ü", "UE"}, {"ß", "SS"}, {"ẞ", "SS"}
    };

    std::string result;
    while (!text.empty()) {
        char c = text.front();
        text.remove_prefix(1);
        if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
        if (c == '\\' && !text.empty() && (text.front() == '\r' || text.front() == '\n'))
            continue; // Accept a pasted Markdown hard line break.
        if (c == '\r') {
            if (!text.empty() && text.front() == '\n') text.remove_prefix(1);
            c = '\n';
        }
        if (c != '\0' && c != '\a' &&
            (letters_text.find(c) != std::string_view::npos || figures_text.find(c) != std::string_view::npos)) {
            result += c;
            continue;
        }
        bool replaced = false;
        for (const auto& [from, to] : replacements) {
            if (c == from.front() && text.substr(0, from.size() - 1) == from.substr(1)) {
                result += to;
                text.remove_prefix(from.size() - 1);
                replaced = true;
                break;
            }
        }
        if (!replaced) throw std::invalid_argument("Unsupported RTTY character");
    }
    return result;
}

std::vector<std::uint8_t> encode_text(std::string_view text, bool& shifted) {
    std::vector<std::uint8_t> codes;
    for (const char c : text) {
        if (c == '\n') {
            codes.push_back(8); // CR
            codes.push_back(2); // LF
        } else if (c == ' ') {
            codes.push_back(space);
            // Keep receivers with either unshift-on-space setting in sync.
            if (shifted) codes.push_back(letters_shift);
            shifted = false;
        } else {
            const auto letter = letters_text.find(c);
            const bool use_figures = letter == std::string_view::npos;
            if (shifted != use_figures) {
                codes.push_back(use_figures ? figures_shift : letters_shift);
                shifted = use_figures;
            }
            codes.push_back(static_cast<std::uint8_t>(use_figures ? figures_text.find(c) : letter));
        }
    }
    return codes;
}
}

struct Encoder::Impl {
    std::deque<std::uint8_t> codes;
    const double amplitude;
    const bool reverse;
    bool continuous = true;
    bool shifted = false, started = false, idle_frame = false;
    unsigned position = 0;
    double phase = 0;
    unsigned leader = 12 * tx_bit_samples;
    unsigned trailer = 3 * tx_bit_samples;

    Impl(unsigned level_percent, bool reversed)
        : amplitude(24576.0 * level_percent / 100), reverse(reversed) {
        if (level_percent < 1 || level_percent > 100)
            throw std::invalid_argument("RTTY TX level must be between 1 and 100");
    }

    std::optional<std::string> enqueue(std::string_view text) {
        if (!continuous) return std::nullopt;
        auto normalized = normalize_text(text);
        if (normalized.empty()) return normalized;
        bool next_shift = shifted;
        const auto frames = encode_text(normalized, next_shift);
        if (codes.size() + frames.size() + (started ? 0 : 1) > tx_frame_limit) return std::nullopt;
        if (!started) codes.push_back(letters_shift);
        codes.insert(codes.end(), frames.begin(), frames.end());
        shifted = next_shift;
        started = true;
        return normalized;
    }

    std::size_t read(std::span<std::int16_t> pcm) {
        constexpr double mark_step = 2 * pi * mark_hz / tx_sample_rate;
        constexpr double space_step = 2 * pi * space_hz / tx_sample_rate;
        std::size_t written = 0;
        while (written < pcm.size()) {
            bool mark = true;
            if (leader) {
                --leader;
            } else if (!codes.empty() || continuous || position != 0) {
                // Once a diddle starts, finish that frame before taking queued text.
                if (position == 0) {
                    idle_frame = codes.empty();
                    if (idle_frame) {
                        shifted = false;
                        started = true;
                    }
                }
                const auto value = idle_frame ? letters_shift : codes.front();
                if (position < start_and_data_samples) {
                    const unsigned bit = position / tx_bit_samples;
                    mark = bit != 0 && ((value >> (bit - 1)) & 1);
                }
                if (++position == frame_samples) {
                    position = 0;
                    if (!idle_frame) codes.pop_front();
                }
            } else {
                if (!trailer) break;
                --trailer;
            }
            pcm[written++] = static_cast<std::int16_t>(std::lround(amplitude * std::sin(phase)));
            phase += mark != reverse ? mark_step : space_step;
            if (phase >= 2 * pi) phase -= 2 * pi;
        }
        return written;
    }
};

Encoder::Encoder(unsigned level_percent, bool reverse)
    : impl_(std::make_unique<Impl>(level_percent, reverse)) {}
Encoder::~Encoder() = default;
std::optional<std::string> Encoder::enqueue(std::string_view text) {
    return impl_->enqueue(text);
}
void Encoder::finish() { impl_->continuous = false; }
std::size_t Encoder::read(std::span<std::int16_t> pcm) {
    return impl_->read(pcm);
}

}
