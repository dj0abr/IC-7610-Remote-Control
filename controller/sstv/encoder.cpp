#include "robot-color.hpp"
#include "timing.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace kmcontrol::sstv {

using namespace detail;

struct Encoder::Impl {
    struct Tone {
        double hz;
        std::int64_t end_sample;
    };

    Timing format;
    Image image;
    const double amplitude;
    const unsigned rate;
    std::vector<Tone> tones;
    std::size_t tone = 0;
    unsigned row = 0;
    std::int64_t line_start_us = 0;
    std::int64_t sample = 0;
    double phase = 0;

    Impl(Mode mode, const Image& pixels, unsigned level_percent, unsigned output_rate)
        : format(timing(mode)), image(pixels), amplitude(24576.0 * level_percent / 100), rate(output_rate) {
        if (rate <= 2 * white_hz) throw std::invalid_argument("SSTV TX sample rate is too low");
        if (level_percent > 100) throw std::invalid_argument("SSTV TX level must be between 0 and 100");
        tones.reserve(3 * width + 7);
        if (format.chroma_scan_us) {
            for (unsigned y = 0; y < format.rows; ++y) {
                for (unsigned x = 0; x < width; ++x) {
                    const auto pixel = image[y].begin() + 3 * x;
                    const auto components = rgb_to_robot(pixel[0], pixel[1], pixel[2]);
                    std::copy(components.begin(), components.end(), pixel);
                }
            }
        }
        append(leader_hz, 300000);
        append(sync_hz, 310000);
        append(leader_hz, 610000);
        append(sync_hz, 640000);
        unsigned parity = 0;
        for (unsigned bit = 0; bit < 7; ++bit) {
            const auto value = (format.vis >> bit) & 1;
            parity ^= value;
            append(value ? 1100 : 1300, 670000 + bit * vis_bit_us);
        }
        append(parity ? 1100 : 1300, 880000);
        line_start_us = image_start_us();
        append(sync_hz, line_start_us);
    }

    std::int64_t image_start_us() const { return 910000 + format.initial_sync_us; }

    std::int64_t samples_at(double microseconds) const {
        return std::llround(microseconds * rate / 1000000.0);
    }

    void append(double hz, double end_us) {
        tones.push_back({hz, samples_at(end_us)});
    }

    void append_scan(unsigned channel, std::int64_t start, std::int64_t duration, bool shared = false) {
        for (unsigned x = 0; x < width; ++x) {
            const auto index = 3 * x + channel;
            double value = image[row][index];
            if (shared) value = (value + image[row ^ 1][index]) * 0.5;
            const auto hz = black_hz + (white_hz - black_hz) * value / 255.0;
            append(hz, start + double(duration) * (x + 1) / width);
        }
    }

    void append_chroma(unsigned channel, std::int64_t offset, double porch_hz) {
        const auto start = line_start_us + offset;
        append(channel == 1 ? black_hz : white_hz, start - robot_chroma_porch_us);
        append(porch_hz, start);
        append_scan(channel, start, format.chroma_scan_us, format.alternating_chroma);
    }

    void encode_line() {
        tones.clear();
        tone = 0;
        if (format.chroma_scan_us) {
            append(sync_hz, line_start_us + format.sync_us);
            const auto start = line_start_us + format.color_start_us[0];
            append(black_hz, start);
            append_scan(0, start, format.scan_us);
            if (format.alternating_chroma) {
                append_chroma(row % 2 + 1, format.color_start_us[1], leader_hz);
            } else {
                append_chroma(1, format.color_start_us[1], leader_hz);
                append_chroma(2, format.color_start_us[2], black_hz);
            }
        } else {
            for (unsigned color : {1u, 2u, 0u}) {
                if ((color == 1 && format.sync_start_us == 0) ||
                    (color == 0 && format.sync_start_us != 0)) {
                    append(sync_hz, line_start_us + format.sync_start_us + format.sync_us);
                }
                const auto start = line_start_us + format.color_start_us[color];
                append(black_hz, start);
                append_scan(color, start, format.scan_us);
            }
        }
        line_start_us += format.line_us;
        append(black_hz, line_start_us);
        ++row;
    }

    std::size_t read(std::int16_t* pcm, std::size_t capacity) {
        std::size_t written = 0;
        while (written < capacity) {
            if (tone == tones.size()) {
                if (row == format.rows) break;
                encode_line();
            }
            const auto current = tones[tone];
            const double step = 2 * pi * current.hz / rate;
            while (sample < current.end_sample && written < capacity) {
                pcm[written++] = std::int16_t(std::lround(amplitude * std::sin(phase)));
                phase += step;
                if (phase >= 2 * pi) phase -= 2 * pi;
                ++sample;
            }
            if (sample == current.end_sample) ++tone;
        }
        return written;
    }
};

Encoder::Encoder(Mode mode, const Image& image, unsigned level_percent, unsigned output_rate)
    : impl_(std::make_unique<Impl>(mode, image, level_percent, output_rate)) {}
Encoder::~Encoder() = default;
std::size_t Encoder::read(std::int16_t* pcm, std::size_t capacity) { return impl_->read(pcm, capacity); }

std::optional<unsigned> Encoder::imageRow(std::size_t queuedSamples) const {
    const auto position = static_cast<std::size_t>(impl_->sample);
    const auto imageStart = static_cast<std::size_t>(impl_->samples_at(impl_->image_start_us()));
    if (queuedSamples > position || position - queuedSamples < imageStart) return std::nullopt;

    const auto elapsed = position - queuedSamples - imageStart;
    const auto samplesPerRow = impl_->format.line_us * (impl_->rate / 1000000.0);
    return std::min(impl_->format.rows - 1, static_cast<unsigned>(elapsed / samplesPerRow));
}

}
