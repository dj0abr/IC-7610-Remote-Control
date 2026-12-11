#include "spectrum.hpp"

#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <numbers>

namespace
{
constexpr int dcGuardBins = 4;
constexpr int spurMarginDb = 12;
constexpr int edgeGuardHz = 30'000;

struct Spur
{
    double offsetHz;
    double dbfs;
    double aboveFloorDb;
};

std::vector<Spur> findPeaks(const std::vector<double>& powers, int limit, double binHz, double normalization)
{
    const double threshold = std::pow(10.0, spurMarginDb / 10.0);
    std::vector<Spur> peaks;
    for (int bin = -limit + 1; bin < limit; ++bin)
    {
        if (std::abs(bin) <= dcGuardBins)
        {
            continue;
        }
        const int index = bin + limit;
        const double value = powers[index];
        const double left = powers[index - 1];
        const double right = powers[index + 1];
        if (value <= left || value <= right || left <= 0 || right <= 0)
        {
            continue;
        }

        // Estimate the local noise outside the Hann main lobe and the DC region.
        constexpr int neighbourhood = 32;
        std::array<double, 2 * neighbourhood> background{};
        auto end = background.begin();
        for (int other = std::max(bin - neighbourhood, -limit); other <= std::min(bin + neighbourhood, limit); ++other)
        {
            if (std::abs(other - bin) > dcGuardBins && std::abs(other) > dcGuardBins)
            {
                *end++ = powers[other + limit];
            }
        }
        const auto middle = background.begin() + (end - background.begin()) / 2;
        std::nth_element(background.begin(), middle, end);
        const double floor = *middle;
        if (floor <= 0 || value < floor * threshold)
        {
            continue;
        }

        const double l = std::log(left);
        const double c = std::log(value);
        const double r = std::log(right);
        const double delta = (l - r) / (2 * (l - 2 * c + r));
        const double peak = std::exp(c - 0.25 * (l - r) * delta);
        peaks.push_back({(bin + delta) * binHz, 10 * std::log10(peak * normalization),
                         10 * std::log10(peak / floor)});
    }
    std::ranges::sort(peaks, std::greater{}, &Spur::dbfs);
    return peaks;
}

bool isSidelobe(const Spur& peak, const Spur& stronger, double binHz)
{
    const double distance = std::abs(peak.offsetHz - stronger.offsetHz) / binHz;
    if (distance <= 2)
    {
        return true;
    }
    const double bins = distance - 0.5;
    const double amplitude = 1.4 / (std::numbers::pi * bins * (bins * bins - 1));
    return peak.dbfs <= stronger.dbfs + 20 * std::log10(amplitude);
}

struct NoiseSection
{
    QString name;
    int low;
    int high;
};

const std::vector<NoiseSection>& amateurSections()
{
    static const auto sections = [] {
        std::vector<NoiseSection> result;
        for (const Band& band : bands())
        {
            if (band.id == QStringLiteral("10m-low") || band.id == QStringLiteral("cb"))
            {
                continue;
            }
            if (band.id == QStringLiteral("10m-high"))
            {
                result.push_back({QStringLiteral("10 m"), 28'000'000, band.highHz});
            }
            else
            {
                result.push_back({band.label, band.lowHz, band.highHz});
            }
        }
        result.push_back({QStringLiteral("6 m"), 50'000'000, 52'000'000});
        return result;
    }();
    return sections;
}
}

int Spectrum::rxScanStepHz(int sampleRate)
{
    return 2 * (std::min(usableHalfWidthHz, sampleRate / 2) - edgeGuardHz);
}

QJsonArray Spectrum::rxBandSections(int lowHz, int highHz)
{
    QJsonArray sections;
    for (const NoiseSection& section : amateurSections())
    {
        const int from = std::max(lowHz, section.low);
        const int to = std::min(highHz, section.high);
        if (from < to)
        {
            sections.append(QJsonObject{{QStringLiteral("band"), section.name},
                                        {QStringLiteral("low_hz"), from}, {QStringLiteral("high_hz"), to}});
        }
    }
    return sections;
}

QJsonObject Spectrum::measureRx(const QByteArray& samples, int centerHz, int sampleRate, int lowHz, int highHz)
{
    const int frames = samples.size() / bytes;
    if (!ready() || frames == 0 || sampleRate <= 0 || lowHz >= highHz)
    {
        return {};
    }
    int clipCount = 0;
    for (int index = 0; index < samples.size() / 2; ++index)
    {
        const auto sample = qFromLittleEndian<qint16>(samples.constData() + 2 * index);
        clipCount += sample == -32768 || sample == 32767;
    }
    const double binHz = static_cast<double>(sampleRate) / size;
    const int limit = std::min(size / 2 - 1, static_cast<int>(usableHalfWidthHz / binHz));
    std::vector<double> powers(2 * limit + 1);
    for (int frame = 0; frame < frames; ++frame)
    {
        transform(samples.constData() + frame * bytes);
        for (int bin = -limit; bin <= limit; ++bin)
        {
            powers[bin + limit] += power(bin);
        }
    }

    const double normalization = m_normalization / static_cast<double>(frames);
    const double bandwidth = 1.5 * sampleRate / (size - 1); // Hann equivalent noise bandwidth.
    const auto density = [&](int from, int to) -> QJsonValue {
        const int first = std::max(-limit, static_cast<int>(std::ceil((from - centerHz) / binHz - 0.5)));
        const int last = std::min(limit, static_cast<int>(std::ceil((to - centerHz) / binHz - 0.5)) - 1);
        std::vector<double> noise;
        for (int bin = first; bin <= last; ++bin)
        {
            if (std::abs(bin) > dcGuardBins)
            {
                noise.push_back(powers[bin + limit]);
            }
        }
        if (noise.empty())
        {
            return QJsonValue::Null;
        }
        const auto middle = noise.begin() + noise.size() / 2;
        std::nth_element(noise.begin(), middle, noise.end());
        const double powerPerHz = *middle * normalization / bandwidth;
        return powerPerHz > 0 ? QJsonValue(10 * std::log10(powerPerHz)) : QJsonValue(QJsonValue::Null);
    };

    auto sections = rxBandSections(lowHz, highHz);
    for (auto section : sections)
    {
        auto fields = section.toObject();
        fields.insert(QStringLiteral("noise_density_dbfs_hz"),
                      density(fields.value(QStringLiteral("low_hz")).toInt(), fields.value(QStringLiteral("high_hz")).toInt()));
        section = fields;
    }

    QJsonArray spurs;
    std::map<double, Spur> accepted;
    const auto peaks = findPeaks(powers, limit, binHz, normalization);
    for (const auto& peak : peaks)
    {
        // Beyond two bins the envelope is bounded by 2.8 / (pi * bins^3).
        // Even the strongest line cannot mask this candidate outside that radius.
        const double ratio = std::pow(10.0, (peaks.front().dbfs - peak.dbfs) / 20);
        const double radius = binHz * std::max(2.0, 0.5 + std::cbrt(2.8 * ratio / std::numbers::pi));
        const auto first = accepted.lower_bound(peak.offsetHz - radius);
        const auto last = accepted.upper_bound(peak.offsetHz + radius);
        if (std::any_of(first, last, [&](const auto& entry) { return isSidelobe(peak, entry.second, binHz); }))
        {
            continue;
        }
        // Lines outside the slice can still produce sidelobes in it.
        accepted.emplace(peak.offsetHz, peak);
        const double frequency = centerHz + peak.offsetHz;
        if (frequency < lowHz || frequency >= highHz)
        {
            continue;
        }
        spurs.append(QJsonObject{{QStringLiteral("frequency_hz"), frequency},
                                 {QStringLiteral("dbfs"), peak.dbfs},
                                 {QStringLiteral("above_floor_db"), peak.aboveFloorDb}});
    }

    return {{QStringLiteral("noise_density_dbfs_hz"), density(lowHz, highHz)},
            {QStringLiteral("clip_count"), clipCount},
            {QStringLiteral("bin_hz"), binHz},
            {QStringLiteral("dc_guard_hz"), (dcGuardBins + 0.5) * binHz},
            {QStringLiteral("bands"), sections},
            {QStringLiteral("spurs"), spurs}};
}
