#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace icom
{
inline constexpr std::uint16_t defaultControlPort = 50001;
inline constexpr char radioAddress[] = "192.168.10.133";
inline constexpr int maxRfPowerLevel = 255;
inline constexpr int rxCivAttempts = 3;
inline constexpr int maxSsbIfFilterWidthCode = 0x40; // 3.6 kHz
inline constexpr std::array<int, 2> centeredTwinPbt{128, 128};
inline constexpr int txAudioRate = 16000;
inline constexpr std::chrono::milliseconds txAudioBuffer{80};
inline constexpr int txAudioBytes = txAudioRate / 50 * 2;
inline constexpr auto txMeterTimeout = std::chrono::milliseconds(12);

enum class Sideband : std::uint8_t { Lsb = 0, Usb = 1 };
enum class DataMode : std::uint8_t { Off = 0, Data1 = 1 };

enum class TxMeter : std::uint8_t { OutputPower = 0x11, Swr = 0x12 };

class CivRejected : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

struct SubRxSettings
{
    int preamp;
    int attenuatorDb;
    bool ipPlus;
    bool digiSel;
    bool operator==(const SubRxSettings&) const = default;
};

struct SubLevelSettings
{
    int rfGain;
    int agc;
    bool operator==(const SubLevelSettings&) const = default;
};

class LanRadio
{
public:
    explicit LanRadio(bool verbose = false, std::string_view address = radioAddress);
    ~LanRadio();

    void connectDefault(std::uint16_t port = defaultControlPort, bool withAudio = false);
    void connect(std::string_view user, std::string_view password,
                 std::uint16_t port = defaultControlPort, bool withAudio = false);
    std::uint64_t frequency();
    std::string mode();
    std::uint64_t mainFrequency();
    std::optional<std::uint64_t> tryReadMainFrequency();
    std::uint64_t subFrequency();
    std::uint64_t setMainFrequency(std::uint64_t hz);
    int rfPower();
    std::optional<int> readMainSMeter();
    std::optional<int> readTxMeter(TxMeter meter, std::chrono::milliseconds timeout);
    void setRfPower(int level);
    void zeroRfPowerOnBothReceivers();
    bool txInhibit();
    void setTxInhibit(bool enabled);
    void setMicGain50Percent();
    int compressor();
    void setCompressor(int enabled);
    int subPreamp();
    void setSubPreamp(int level);
    int subAntenna();
    void setSubAntenna(int antenna);
    SubLevelSettings subLevelSettings();
    void setSubLevelSettings(const SubLevelSettings& desired);
    SubRxSettings subRxSettings(int centerHz);
    void setSubRxSettings(int centerHz, const SubRxSettings& desired);
    void service();
    bool txAudioReady() const;
    bool transmitting(int attempts = 1);
    bool voiceTxMode();
    bool digitalTxMode(Sideband sideband);
    int setMainSideband(Sideband sideband, DataMode dataMode, std::optional<int> preset = std::nullopt);
    int mainIfFilterWidthCode();
    void setMainIfFilterWidthCode(int widthCode);
    std::array<int, 2> mainTwinPbt();
    void setMainTwinPbt(const std::array<int, 2>& positions);
    void setPtt(bool pressed);
    void releasePtt() noexcept;
    void sendTxAudio(std::span<const char> pcm);

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
}
