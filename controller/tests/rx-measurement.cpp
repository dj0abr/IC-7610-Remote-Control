#include "rx-measurement.hpp"
#include "spectrum.hpp"

#include <QtEndian>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <random>

namespace
{
constexpr int sampleRate = 1'920'000;
constexpr int centerHz = 28'440'000;
constexpr int low = 28'000'000;
constexpr int high = 29'000'000;
constexpr int count = 16 * Spectrum::size;
constexpr double toneHz = 24678.25;

void require(bool pass, const char* message)
{
    if (!pass)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

QByteArray input(double noise, double tone = 0, bool clip = false)
{
    QByteArray samples(count * 4, Qt::Uninitialized);
    std::mt19937 engine(7610);
    std::normal_distribution<double> normal(0, noise);
    for (int index = 0; index < count; ++index)
    {
        const double angle = 2 * std::numbers::pi * index * toneHz / sampleRate;
        const double outside = 2 * std::numbers::pi * index * -490'000.3 / sampleRate;
        const auto i = std::lround(120 + normal(engine) + tone * std::cos(angle) + tone * std::cos(outside));
        const auto q = std::lround(-70 + normal(engine) + tone * std::sin(angle) + tone * std::sin(outside));
        qToLittleEndian(static_cast<qint16>(i), samples.data() + index * 4);
        qToLittleEndian(static_cast<qint16>(q), samples.data() + index * 4 + 2);
    }
    if (clip) qToLittleEndian<qint16>(32767, samples.data() + 4);
    return samples;
}
}

int main()
{
    const int stepHz = Spectrum::rxScanStepHz(sampleRate);
    require(stepHz == 1'600'000 && Spectrum::rxScanStepHz(960'000) < stepHz, "Step must follow usable I/Q bandwidth");
    const RxScanPlan scan{27'900'000, 31'250'000, stepHz};
    require(scan.valid() && scan.windows() == 3 && scan.count() == 9, "Wrong scan dimensions");
    require(scan.low(0) == scan.startHz && scan.high(2) == scan.low(3) && scan.high(8) == scan.stopHz,
            "Scan windows must cover the selected range");
    require(scan.center(3) - scan.center(0) == stepHz && scan.center(8) < scan.low(8),
            "Wrong scan spacing or DC guard for the short last window");
    require(scan.preamp(2) == 2 && scan.preamp(3) == 0, "Wrong preamp sequence");
    const RxScanPlan narrow{30'000, 31'000, stepHz};
    require(narrow.center(0) > narrow.stopHz, "The low tune limit must allow a narrow scan");
    const RxScanPlan crossing{49'800'000, 50'300'000, stepHz};
    require(crossing.windows() == 2 && crossing.high(0) == crossing.low(3) &&
            crossing.center(0) < RxScanPlan::vhfBoundaryHz && crossing.center(3) >= RxScanPlan::vhfBoundaryHz,
            "The 50 MHz part needs its own receiver setting");
    require(!RxScanPlan{31'000, 30'000, stepHz}.valid(), "Invalid selection accepted");

    Spectrum spectrum;
    require(spectrum.ready(), "FFT is unavailable");
    const auto ref = spectrum.measureRx(input(40), centerHz, sampleRate, low, high);
    const auto ant = spectrum.measureRx(input(40 * std::sqrt(10.0), 4000), centerHz, sampleRate, low, high);
    const auto floor = [](const QJsonObject& result) { return result.value(QStringLiteral("noise_density_dbfs_hz")).toDouble(); };
    const double expected = 10 * std::log10(2 * 40.0 * 40 / (32768.0 * 32768 * sampleRate));
    require(std::abs(floor(ref) - expected) < 0.3, "Noise density must be normalized by the Hann noise bandwidth");
    require(std::abs(floor(ant) - floor(ref) - 10) < 0.1, "Tone biased the estimated antenna noise increase");
    require(ref.value(QStringLiteral("spurs")).toArray().isEmpty(), "Noise or DC produced a spur");
    const auto spurs = ant.value(QStringLiteral("spurs")).toArray();
    require(spurs.size() == 1, "A tone outside the selected range or a sidelobe was reported");
    const auto line = spurs[0].toObject();
    require(std::abs(line.value(QStringLiteral("frequency_hz")).toDouble() - centerHz - toneHz) < 0.5,
            "Wrong absolute spur frequency");
    require(std::abs(line.value(QStringLiteral("dbfs")).toDouble() - 20 * std::log10(4000.0 / 32768)) < 0.2,
            "Wrong spur level");
    const auto band = ant.value(QStringLiteral("bands")).toArray()[0].toObject();
    require(band.value(QStringLiteral("band")).toString() == QStringLiteral("10 m") && std::abs(floor(band) - floor(ant)) < 0.01,
            "Band statistics must use only the intersection with the measured range");
    const auto clip = spectrum.measureRx(input(40, 0, true), centerHz, sampleRate, low, high);
    require(clip.value(QStringLiteral("clip_count")).toInt() == 1, "Clipping was not detected");
    auto comb = input(40);
    for (int index = 0; index < count; ++index)
    {
        const double phase = 2 * std::numbers::pi * index / sampleRate;
        // A periodic pulse with zero mean gives 30 independent lines on each side of DC.
        const double angle = std::remainder(phase * 11'000, 2 * std::numbers::pi);
        const double sum = std::abs(angle) < 1e-10 ? 30 :
            std::cos(15.5 * angle) * std::sin(15 * angle) / std::sin(0.5 * angle);
        auto* sample = comb.data() + index * 4;
        const int i = qFromLittleEndian<qint16>(sample) + std::lround(210 * sum);
        qToLittleEndian(static_cast<qint16>(i), sample);
    }
    const auto dense = spectrum.measureRx(comb, centerHz, sampleRate, low, high);
    require(dense.value(QStringLiteral("spurs")).toArray().size() == 60, "Detected lines must not be capped");
    const auto dc = spectrum.measureRx(input(40), centerHz, sampleRate, centerHz - 20, centerHz + 20);
    require(dc.value(QStringLiteral("noise_density_dbfs_hz")).isNull(), "DC gap produced a noise value");
}
