#include "../rtty/rtty.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <vector>

using namespace kmcontrol::rtty;

namespace
{
void require(bool ok, const char* text)
{
    if (!ok) throw std::runtime_error(text);
}

double tonePower(std::span<const std::int16_t> pcm, unsigned hz)
{
    double i = 0, q = 0;
    for (std::size_t n = 0; n < pcm.size(); ++n)
    {
        const double phase = 2 * std::numbers::pi * hz * n / tx_sample_rate;
        i += pcm[n] * std::cos(phase);
        q += pcm[n] * std::sin(phase);
    }
    return i * i + q * q;
}

void roundTrip(bool reverse)
{
    Encoder encoder(50, reverse);
    std::vector<std::int16_t> pcm;
    std::array<std::int16_t, 320> packet;
    const auto read = [&] {
        const auto count = encoder.read(packet);
        pcm.insert(pcm.end(), packet.begin(), packet.begin() + count);
        return count == packet.size();
    };
    for (int i = 0; i < 21; ++i)
    {
        require(read(), "The live encoder ran out of LTRS diddles");
    }
    require(encoder.enqueue("cq 59 ") == "CQ 59 ", "Live ASCII normalization");
    require(encoder.enqueue("größe\r\n") == "GROESSE\n", "UTF-8 and CR/LF normalization");
    encoder.finish();
    require(!encoder.enqueue("LATE"), "The queue accepted text after finish");
    while (read()) {}
    require(encoder.read(packet) == 0, "Encoder must stay at EOF");

    const auto leader = std::span(pcm).first(352 * 12);
    require(tonePower(leader, reverse ? space_hz : mark_hz) >
            100 * tonePower(leader, reverse ? mark_hz : space_hz), "Incorrect Mark frequency");
    require(*std::max_element(pcm.begin(), pcm.end()) == 12288, "Incorrect TX level");
    // Interpolate the 16-kHz LAN PCM at the receiver's 12-kHz sample positions.
    std::string text;
    Decoder decoder([&](char c) { text += c; }, reverse);
    std::vector<float> audio;
    for (std::size_t n = 0; n * 4 / 3 + 1 < pcm.size(); ++n)
    {
        const auto i = n * 4 / 3;
        const auto fraction = static_cast<float>(n * 4 % 3) / 3;
        audio.push_back((pcm[i] + (pcm[i + 1] - pcm[i]) * fraction) / 32768);
    }
    for (std::size_t i = 0; i < audio.size(); i += 240)
    {
        decoder.push(std::span(audio).subspan(i, std::min<std::size_t>(240, audio.size() - i)));
    }
    require(text == "CQ 59 GROESSE\r\n", "16-kHz waveform did not decode as the queued text");
}

void queueLimit()
{
    Encoder encoder(100, false);
    require(!encoder.enqueue(std::string(tx_frame_limit, 'A')), "Overflowing enqueue was accepted");
    require(encoder.enqueue(std::string(tx_frame_limit - 1, 'A')).has_value(), "Queue did not roll back overflow");
    require(!encoder.enqueue("A"), "Full queue accepted another character");
    try
    {
        encoder.enqueue("@");
        throw std::runtime_error("Unsupported character was accepted");
    }
    catch (const std::invalid_argument&) {}
}
}

int main()
{
    try
    {
        roundTrip(false);
        roundTrip(true);
        queueLimit();
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
