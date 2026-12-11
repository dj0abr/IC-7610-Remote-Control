#include "spectrum.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QtEndian>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <random>

namespace
{
constexpr int sampleRate = 1920000;
constexpr int testCenterHz = 7050000;
constexpr int count = 8 * Spectrum::size;
constexpr double toneHz = 24678.25;

void require(bool pass, const char* message)
{
    if (!pass)
    {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

QByteArray input(double amplitude, double offsetHz = toneHz, double phaseOffset = 0,
                 double otherAmplitude = 0, double otherOffsetHz = toneHz)
{
    QByteArray samples(count * 4, Qt::Uninitialized);
    std::mt19937 engine(7610);
    std::normal_distribution<double> normal(0, 1);
    const double phase = 13 * std::numbers::pi / 180;
    for (int index = 0; index < count; ++index)
    {
        const double a = normal(engine);
        const double b = normal(engine);
        const double angle = 2 * std::numbers::pi * index * offsetHz / sampleRate + phaseOffset;
        const double otherAngle = 2 * std::numbers::pi * index * otherOffsetHz / sampleRate;
        const double i = 12 + 48 * a + amplitude * std::cos(angle) + otherAmplitude * std::cos(otherAngle);
        const double q = -7 + 24 * (std::sin(phase) * a + std::cos(phase) * b) +
                         amplitude * std::sin(angle) + otherAmplitude * std::sin(otherAngle);
        qToLittleEndian(static_cast<qint16>(std::lround(i)), samples.data() + index * 4);
        qToLittleEndian(static_cast<qint16>(std::lround(q)), samples.data() + index * 4 + 2);
    }
    return samples;
}

void testCarrierRemoval(Spectrum& spectrum, int centerHz, double carrierHz)
{
    constexpr auto correctionKey = "carrier_correction";
    constexpr double amplitude = 6000;
    constexpr double phase = 1.07;
    const auto raw = spectrum.measureRx(input(amplitude, carrierHz - centerHz, phase), centerHz, sampleRate);
    const auto corrected = raw.value(QLatin1String(correctionKey)).toObject();
    const auto value = [&corrected](const char* name) { return corrected.value(QLatin1String(name)).toDouble(); };
    require(corrected.value(QStringLiteral("status")).toString() == QStringLiteral("removed"), "Expected coherent carrier");
    require(std::abs(value("carrier_hz") - carrierHz) < 0.02, "Carrier frequency was not refined across the capture");
    require(std::abs(value("amplitude_i") - amplitude * std::cos(phase)) < 1, "Wrong in-phase carrier amplitude");
    require(std::abs(value("amplitude_q") - amplitude * std::sin(phase)) < 1, "Wrong quadrature carrier amplitude");
    require(std::abs(value("rms_dbfs") - (-55.72)) < 0.1, "Removing the carrier did not recover the input noise RMS");
    require(std::abs(value("dc_i") - 12) < 0.25, "Removing the carrier changed the DC offset");
    require(raw.value(QStringLiteral("rms_dbfs")).toDouble() - value("rms_dbfs") > 40,
            "The original RMS should retain the carrier contribution");
    require(raw.value(QStringLiteral("spurs")).toArray().size() == 1, "The original spur was lost");
    require(corrected.value(QStringLiteral("points")).toArray().size() == 768, "Wrong corrected point count");
    for (const char* channel : {"histogram_i", "histogram_q"})
    {
        int total = 0;
        for (const auto& bucket : corrected.value(QLatin1String(channel)).toArray())
        {
            total += bucket.toInt();
        }
        require(total == count, "The corrected histogram dropped samples");
    }
    require(QJsonDocument(corrected).toJson(QJsonDocument::Compact).size() < 30 * 1024,
            "The corrected result exceeds the WebSocket bridge limit");
}

}

int main()
{
    Spectrum spectrum;
    require(spectrum.ready(), "FFT is unavailable");
    const auto noise = spectrum.measureRx(input(0), testCenterHz, sampleRate);
    auto value = [&noise](const char* name) { return noise.value(QLatin1String(name)).toDouble(); };
    require(std::abs(value("dc_i") - 12) < 0.25, "Wrong I offset");
    require(std::abs(value("dc_q") + 7) < 0.25, "Wrong Q offset");
    require(std::abs(value("amplitude_db") - 6.02) < 0.05, "Wrong amplitude imbalance");
    require(std::abs(value("phase_deg") - 13) < 0.2, "Wrong phase error");
    require(std::abs(value("rms_dbfs") - (-55.72)) < 0.1, "Wrong complex RMS");
    require(value("noise_floor_dbfs") > -110 && value("noise_floor_dbfs") < -100, "Wrong FFT noise floor");
    require(noise.value(QStringLiteral("spurs")).toArray().isEmpty(), "Random noise produced a spur");
    require(noise.value(QStringLiteral("points")).toArray().size() == 768, "Wrong point count");
    for (const auto& channel : {QStringLiteral("histogram_i"), QStringLiteral("histogram_q")})
    {
        int total = 0;
        for (const auto& bucket : noise.value(channel).toArray())
        {
            total += bucket.toInt();
        }
        require(total == count, "Histogram lost samples");
    }

    const auto tone = spectrum.measureRx(input(6000), testCenterHz, sampleRate);
    const auto spurs = tone.value(QStringLiteral("spurs")).toArray();
    require(spurs.size() == 1, "Tone and its window sidelobes should yield one spur");
    const auto spur = spurs[0].toObject();
    require(std::abs(spur.value(QStringLiteral("offset_hz")).toDouble() - toneHz) < 0.5, "Wrong spur offset");
    require(std::abs(spur.value(QStringLiteral("dbfs")).toDouble() - 20 * std::log10(6000.0 / 32768)) < 0.2,
            "Wrong spur level");

    constexpr double nominal = 122'880'000.0 / 90;
    testCarrierRemoval(spectrum, 1'800'000, nominal + 12.73);
    testCarrierRemoval(spectrum, 3'500'000, 2 * nominal - 21.23);
    require(!tone.contains(QStringLiteral("carrier_correction")), "Correction is only for the two affected bands");

    const auto missing = spectrum.measureRx(input(0), 1'800'000, sampleRate).value(QStringLiteral("carrier_correction")).toObject();
    require(missing.value(QStringLiteral("status")).toString() == QStringLiteral("missing"),
            "A noise-only capture should not be corrected");

    const auto twoTones = spectrum.measureRx(input(1000, nominal - 1'800'000, 0, 3000), 1'800'000, sampleRate);
    const auto corrected = twoTones.value(QStringLiteral("carrier_correction")).toObject();
    require(std::abs(corrected.value(QStringLiteral("carrier_hz")).toDouble() - nominal) < 0.02,
            "Correction selected an unrelated stronger carrier");
    require(std::abs(corrected.value(QStringLiteral("rms_dbfs")).toDouble() - 20 * std::log10(3000.0 / 32768)) < 0.2,
            "An unrelated carrier was removed");


    constexpr int generatorCenter = 14'000'000;
    const auto reference = spectrum.measureRx(input(0), generatorCenter, sampleRate);
    const double expectedDensity = 10 * std::log10((48.0 * 48 + 24.0 * 24) / (32768.0 * 32768 * sampleRate));
    require(std::abs(reference.value(QStringLiteral("noise_density_dbfs_hz")).toDouble() - expectedDensity) < 0.3,
            "Incorrect local noise density or equivalent noise bandwidth");

    const auto calibration = spectrum.measureTone(input(1000, 50'000.3), generatorCenter, sampleRate, 14'050'000, false);
    require(calibration.value(QStringLiteral("tone_status")).toString() == QStringLiteral("measured"), "Calibration tone missed");
    require(std::abs(calibration.value(QStringLiteral("actual_hz")).toDouble() - 14'050'000.3) < 0.02,
            "Incorrect absolute generator frequency");
    require(std::abs(calibration.value(QStringLiteral("signal_dbfs")).toDouble() - 20 * std::log10(1000.0 / 32768)) < 0.1,
            "Incorrect calibrated tone level");

    const auto mirror = spectrum.measureTone(input(3000, 200'000.4, 0, 30, -200'000.4), generatorCenter,
                                             sampleRate, 14'200'000, true);
    require(std::abs(mirror.value(QStringLiteral("irr_db")).toDouble() - 40) < 0.2, "Wrong image rejection");
    const auto mirrorLimit = spectrum.measureTone(input(3000, 200'000.4), generatorCenter, sampleRate, 14'200'000, true);
    require(mirrorLimit.value(QStringLiteral("irr_lower_db")).toDouble() > 60 &&
            !mirrorLimit.contains(QStringLiteral("irr_db")), "Expected an image-rejection lower bound");

    const auto skirt = spectrum.measureTone(input(1000, 950'000.4), 13'050'000, sampleRate, generatorCenter, false);
    require(skirt.value(QStringLiteral("tone_status")).toString() == QStringLiteral("measured"),
            "The raw DDC skirt outside the interactive FFT span should be measurable");
    const auto dc = spectrum.measureTone(input(0), generatorCenter, sampleRate, generatorCenter, false);
    const auto endpoint = spectrum.measureTone(input(0), 13'040'000, sampleRate, generatorCenter, false);
    require(dc.value(QStringLiteral("tone_status")).toString() == QStringLiteral("dc") &&
            endpoint.value(QStringLiteral("tone_status")).toString() == QStringLiteral("nyquist"),
            "DC and Nyquist must remain unqualified");

}
