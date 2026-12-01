#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace kmcontrol::rtty {

inline constexpr unsigned sample_rate = 12000;
inline constexpr unsigned mark_hz = 1000;
inline constexpr unsigned space_hz = 830;

// LAN TX audio is clocked at 16 kHz. A 22 ms RTTY bit takes 352 samples.
inline constexpr unsigned tx_sample_rate = 16000;
inline constexpr std::size_t tx_frame_limit = 512;
inline constexpr std::size_t tx_text_bytes = 1024;

class Encoder {
public:
    Encoder(unsigned level_percent, bool reverse);
    ~Encoder();

    // Enqueue a complete input atomically. Returns the normalized text or nullopt
    // when the pending frames would exceed the queue limit.
    std::optional<std::string> enqueue(std::string_view text);
    void finish();
    // A short read signals the end of the transmission, including its Mark trailer.
    std::size_t read(std::span<std::int16_t> pcm);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class Decoder {
public:
    // The callback runs synchronously in push() and receives CR and LF as sent.
    using Character = std::function<void(char)>;
    explicit Decoder(Character character, bool reverse = false);
    ~Decoder();

    void push(std::span<const float> audio);
    // Drop a partial character, filter history and the current letters/figures shift.
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
