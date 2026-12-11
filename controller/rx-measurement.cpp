#include "spectrum.hpp"

#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <functional>
#include <numbers>
#include <optional>

namespace
{
constexpr int fullScale = 32768;
constexpr int histogramBins = 81;
constexpr int cloudPoints = 768;
constexpr int dcGuardBins = 4;
constexpr int spurMarginDb = 12;
constexpr int maxSpurs = 12;
constexpr double adcClockHz = 122'880'000;
constexpr double carrierSearchHz = 100;
constexpr int carrierFitBlocks = 64;
constexpr double minCarrierCoherence = 0.8;

using Complex = std::complex<double>;

struct IqSample
{
    int i;
    int q;
};

IqSample sampleAt(const QByteArray& samples, int index)
{
    const char* data = samples.constData() + 4 * index;
    return {qFromLittleEndian<qint16>(data), qFromLittleEndian<qint16>(data + 2)};
}

struct SampleMoments
{
    qint64 sumI = 0;
    qint64 sumQ = 0;
    qint64 sumII = 0;
    qint64 sumQQ = 0;
    qint64 sumIQ = 0;
    int peak = 1;

    void add(IqSample sample)
    {
        const auto [i, q] = sample;
        sumI += i;
        sumQ += q;
        sumII += i * i;
        sumQQ += q * q;
        sumIQ += i * q;
        peak = std::max({peak, std::abs(i), std::abs(q)});
    }
};

QJsonValue decibels(double power)
{
    return power > 0 ? QJsonValue(10 * std::log10(power)) : QJsonValue(QJsonValue::Null);
}

QJsonArray histogramJson(const std::array<int, histogramBins>& histogram)
{
    QJsonArray result;
    for (const int count : histogram)
    {
        result.append(count);
    }
    return result;
}

struct Spur
{
    double offsetHz;
    double dbfs;
    double aboveFloorDb;
};

std::vector<Spur> findPeaks(const std::vector<double>& powers, int limit, double binHz, double normalization,
                            std::optional<double> targetOffset = std::nullopt)
{
    const double threshold = std::pow(10.0, spurMarginDb / 10.0);
    std::vector<Spur> peaks;
    const int first = targetOffset ? std::max(-limit + 1, static_cast<int>(std::floor((*targetOffset - carrierSearchHz) / binHz)))
                                   : -limit + 1;
    const int last = targetOffset ? std::min(limit - 1, static_cast<int>(std::ceil((*targetOffset + carrierSearchHz) / binHz)))
                                  : limit - 1;
    for (int bin = first; bin <= last; ++bin)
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

        // Estimate the local noise while excluding the Hann main lobe and the DC region.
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

        // Interpolate the peak in log power to reduce error between FFT bins.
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

QJsonArray reportSpurs(const std::vector<Spur>& peaks, double binHz)
{
    QJsonArray result;
    std::vector<Spur> reported;
    for (const auto& peak : peaks)
    {
        const bool maskedBySidelobe = std::ranges::any_of(reported, [&](const Spur& stronger) {
            const double distance = std::abs(peak.offsetHz - stronger.offsetHz) / binHz;
            if (distance <= 2)
            {
                return true;
            }
            // Upper envelope of the Hann sidelobes, with margin for interpolation error.
            const double bins = distance - 0.5;
            const double amplitude = 1.4 / (std::numbers::pi * bins * (bins * bins - 1));
            return peak.dbfs <= stronger.dbfs + 20 * std::log10(amplitude);
        });
        if (maskedBySidelobe)
        {
            continue;
        }
        reported.push_back(peak);
        result.append(QJsonObject{{QStringLiteral("offset_hz"), peak.offsetHz},
                                  {QStringLiteral("dbfs"), peak.dbfs},
                                  {QStringLiteral("above_floor_db"), peak.aboveFloorDb}});
        if (result.size() == maxSpurs)
        {
            break;
        }
    }
    return result;
}

double expectedCarrierHz(int centerHz)
{
    if (centerHz == 1'800'000)
    {
        return adcClockHz / 90;
    }
    if (centerHz == 3'500'000)
    {
        return adcClockHz / 45;
    }
    return 0;
}

Complex carrierStep(double offsetHz, int sampleRate)
{
    return std::polar(1.0, 2 * std::numbers::pi * offsetHz / sampleRate);
}

struct Carrier
{
    double offsetHz;
    Complex amplitude;
};

std::optional<Carrier> fitCarrier(const QByteArray& samples, double seedOffsetHz, int sampleRate)
{
    const int count = samples.size() / 4;
    const int blockSize = count / carrierFitBlocks;
    const Complex mixer = carrierStep(-seedOffsetHz, sampleRate);
    Complex reference(1, 0);
    std::array<Complex, carrierFitBlocks> correlations{};
    for (int block = 0; block < carrierFitBlocks; ++block)
    {
        const int end = (block + 1) * blockSize;
        for (int index = block * blockSize; index < end; ++index)
        {
            const auto [i, q] = sampleAt(samples, index);
            correlations[block] += Complex(i, q) * reference;
            reference *= mixer;
        }
    }

    // The FFT peak gives a coarse offset. Unwrap the demodulated block phases
    // and fit their slope to resolve frequency over the full capture.
    double previousPhase = std::arg(correlations.front());
    double phase = previousPhase;
    double covariance = 0;
    double positionPower = 0;
    for (int block = 0; block < carrierFitBlocks; ++block)
    {
        const double currentPhase = std::arg(correlations[block]);
        phase += std::remainder(currentPhase - previousPhase, 2 * std::numbers::pi);
        previousPhase = currentPhase;
        const double position = block - (carrierFitBlocks - 1) / 2.0;
        covariance += position * phase;
        positionPower += position * position;
    }
    const double slope = covariance / positionPower;
    const double offsetHz = seedOffsetHz + slope * sampleRate / (2 * std::numbers::pi * blockSize);
    if (std::abs(offsetHz - seedOffsetHz) > static_cast<double>(sampleRate) / (2 * blockSize))
    {
        return std::nullopt;
    }

    // Compare the energy in the fitted steady carrier with the energy in the
    // block correlations. Reject broad, intermittent, or drifting peaks.
    Complex aligned{};
    double power = 0;
    for (int block = 0; block < carrierFitBlocks; ++block)
    {
        aligned += correlations[block] * std::polar(1.0, -slope * block);
        power += std::norm(correlations[block]);
    }
    if (power <= 0 || std::norm(aligned) < minCarrierCoherence * carrierFitBlocks * power)
    {
        return std::nullopt;
    }

    const Complex refinedMixer = carrierStep(-offsetHz, sampleRate);
    reference = {1, 0};
    Complex amplitude{};
    for (int index = 0; index < count; ++index)
    {
        const auto [i, q] = sampleAt(samples, index);
        amplitude += Complex(i, q) * reference;
        reference *= refinedMixer;
    }
    return Carrier{offsetHz, amplitude / static_cast<double>(count)};
}

QJsonObject carrierCorrection(const QByteArray& samples, const std::vector<Spur>& peaks,
                              int centerHz, int sampleRate, double nominalHz)
{
    QJsonObject result{{QStringLiteral("nominal_hz"), nominalHz}};
    const auto candidate = std::ranges::find_if(peaks, [=](const Spur& peak) {
        return std::abs(centerHz + peak.offsetHz - nominalHz) <= carrierSearchHz;
    });
    if (candidate == peaks.end())
    {
        result.insert(QStringLiteral("status"), QStringLiteral("missing"));
        return result;
    }
    const auto carrier = fitCarrier(samples, candidate->offsetHz, sampleRate);
    if (!carrier || std::abs(centerHz + carrier->offsetHz - nominalHz) > carrierSearchHz)
    {
        result.insert(QStringLiteral("status"), QStringLiteral("unstable"));
        return result;
    }

    const int count = samples.size() / 4;
    std::vector<std::complex<float>> corrected;
    corrected.reserve(count);
    const Complex step = carrierStep(carrier->offsetHz, sampleRate);
    Complex tone = carrier->amplitude;
    Complex sum{};
    double energy = 0;
    double peak = 1;
    for (int index = 0; index < count; ++index)
    {
        const auto [i, q] = sampleAt(samples, index);
        const Complex value = Complex(i, q) - tone;
        tone *= step;
        sum += value;
        energy += std::norm(value);
        peak = std::max({peak, std::abs(value.real()), std::abs(value.imag())});
        corrected.emplace_back(static_cast<float>(value.real()), static_cast<float>(value.imag()));
    }
    const Complex mean = sum / static_cast<double>(count);
    const double rmsPower = (energy / count - std::norm(mean)) / (fullScale * static_cast<double>(fullScale));

    const double range = std::ceil(peak);
    const auto histogramIndex = [range](double value) {
        return std::clamp(static_cast<int>((value + range) * histogramBins / (2 * range)), 0, histogramBins - 1);
    };
    std::array<int, histogramBins> histogramI{};
    std::array<int, histogramBins> histogramQ{};
    for (const auto& value : corrected)
    {
        ++histogramI[histogramIndex(value.real())];
        ++histogramQ[histogramIndex(value.imag())];
    }

    QJsonArray points;
    for (int index = 0; index < cloudPoints; ++index)
    {
        const auto value = corrected[static_cast<qint64>(index) * count / cloudPoints];
        // Retain sub-LSB values while keeping the result within the WebSocket bridge's line limit.
        points.append(QJsonArray{std::round(value.real() * 1000.0) / 1000.0,
                                 std::round(value.imag() * 1000.0) / 1000.0});
    }
    result.insert(QStringLiteral("status"), QStringLiteral("removed"));
    result.insert(QStringLiteral("carrier_hz"), centerHz + carrier->offsetHz);
    result.insert(QStringLiteral("carrier_dbfs"), decibels(std::norm(carrier->amplitude) /
        (fullScale * static_cast<double>(fullScale))));
    result.insert(QStringLiteral("amplitude_i"), carrier->amplitude.real());
    result.insert(QStringLiteral("amplitude_q"), carrier->amplitude.imag());
    result.insert(QStringLiteral("rms_dbfs"), decibels(rmsPower));
    result.insert(QStringLiteral("dc_i"), mean.real());
    result.insert(QStringLiteral("dc_q"), mean.imag());
    result.insert(QStringLiteral("points"), points);
    result.insert(QStringLiteral("histogram_peak"), range);
    result.insert(QStringLiteral("histogram_i"), histogramJson(histogramI));
    result.insert(QStringLiteral("histogram_q"), histogramJson(histogramQ));
    return result;
}

}

QJsonObject Spectrum::measureRx(const QByteArray& samples, int centerHz, int sampleRate)
{
    const int count = samples.size() / 4;
    const int frames = count / size;
    SampleMoments moments;
    for (int index = 0; index < count; ++index)
    {
        moments.add(sampleAt(samples, index));
    }
    const double meanI = static_cast<double>(moments.sumI) / count;
    const double meanQ = static_cast<double>(moments.sumQ) / count;
    const double varianceI = std::max(0.0, static_cast<double>(moments.sumII) / count - meanI * meanI);
    const double varianceQ = std::max(0.0, static_cast<double>(moments.sumQQ) / count - meanQ * meanQ);
    const double covariance = static_cast<double>(moments.sumIQ) / count - meanI * meanQ;
    const double rmsPower = (varianceI + varianceQ) / (fullScale * static_cast<double>(fullScale));
    const bool hasIqEstimate = varianceI > 0 && varianceQ > 0;
    QJsonValue imbalance(QJsonValue::Null);
    QJsonValue phase(QJsonValue::Null);
    if (hasIqEstimate)
    {
        imbalance = decibels(varianceI / varianceQ);
        const double correlation = std::clamp(covariance / std::sqrt(varianceI * varianceQ), -1.0, 1.0);
        phase = std::asin(correlation) * 180 / std::numbers::pi;
    }

    std::array<int, histogramBins> histogramI{};
    std::array<int, histogramBins> histogramQ{};
    const auto histogramIndex = [peak = moments.peak](int value) {
        return std::min(histogramBins - 1, (value + peak) * histogramBins / (2 * peak));
    };
    for (int index = 0; index < count; ++index)
    {
        const auto [i, q] = sampleAt(samples, index);
        ++histogramI[histogramIndex(i)];
        ++histogramQ[histogramIndex(q)];
    }
    QJsonArray points;
    for (int index = 0; index < cloudPoints; ++index)
    {
        const auto [i, q] = sampleAt(samples, static_cast<qint64>(index) * count / cloudPoints);
        points.append(QJsonArray{i, q});
    }

    const double binHz = static_cast<double>(sampleRate) / size;
    const int limit = std::min(size / 2 - 1, static_cast<int>(usableHalfWidthHz / binHz));
    std::vector<double> powers(2 * limit + 1);
    for (int frame = 0; frame < frames; ++frame)
    {
        transform(samples.constData() + frame * bytes, meanI, meanQ);
        for (int bin = -limit; bin <= limit; ++bin)
        {
            powers[bin + limit] += power(bin);
        }
    }

    auto noise = powers;
    noise.erase(noise.begin() + limit - dcGuardBins, noise.begin() + limit + dcGuardBins + 1);
    const auto median = noise.begin() + noise.size() / 2;
    std::nth_element(noise.begin(), median, noise.end());
    const double normalization = m_normalization / static_cast<double>(frames);
    const auto peaks = findPeaks(powers, limit, binHz, normalization);
    QJsonObject result{{QStringLiteral("center_hz"), centerHz},
            {QStringLiteral("sample_rate"), sampleRate},
            {QStringLiteral("sample_count"), count},
            {QStringLiteral("span_hz"), 2 * limit * binHz},
            {QStringLiteral("bin_hz"), binHz},
            {QStringLiteral("noise_floor_dbfs"), decibels(*median * normalization)},
            {QStringLiteral("rms_dbfs"), decibels(rmsPower)},
            {QStringLiteral("dc_i"), meanI},
            {QStringLiteral("dc_q"), meanQ},
            {QStringLiteral("amplitude_db"), imbalance},
            {QStringLiteral("phase_deg"), phase},
            {QStringLiteral("points"), points},
            {QStringLiteral("histogram_peak"), moments.peak},
            {QStringLiteral("histogram_i"), histogramJson(histogramI)},
            {QStringLiteral("histogram_q"), histogramJson(histogramQ)},
            {QStringLiteral("spurs"), reportSpurs(peaks, binHz)},
            {QStringLiteral("spur_margin_db"), spurMarginDb}};
    if (centerHz == 14'000'000)
    {
        constexpr int noiseOffsetHz = 50'000;
        constexpr int noiseHalfWidthHz = 2500;
        const auto lo = powers.begin() + limit + static_cast<int>(std::ceil((noiseOffsetHz - noiseHalfWidthHz) / binHz));
        const auto hi = powers.begin() + limit + static_cast<int>(std::floor((noiseOffsetHz + noiseHalfWidthHz) / binHz)) + 1;
        std::vector<double> local(lo, hi);
        const auto middle = local.begin() + local.size() / 2;
        std::nth_element(local.begin(), middle, local.end());
        const double threshold = *middle * std::pow(10.0, spurMarginDb / 10.0);
        double sum = 0;
        int n = 0;
        for (const double value : local)
        {
            if (value <= threshold)
            {
                sum += value;
                ++n;
            }
        }
        // The window's coherent gain sets the tone scale. Divide noise per bin
        // by the equivalent noise bandwidth of the symmetric Hann window.
        const double enbwHz = 1.5 * sampleRate / (size - 1);
        result.insert(QStringLiteral("noise_density_dbfs_hz"), n > 0 ? decibels(sum * normalization / (enbwHz * n)) : QJsonValue());
    }
    const double nominalHz = expectedCarrierHz(centerHz);
    if (nominalHz > 0)
    {
        result.insert(QStringLiteral("carrier_correction"), carrierCorrection(samples, peaks, centerHz, sampleRate, nominalHz));
    }
    return result;
}

QJsonObject Spectrum::measureTone(const QByteArray& samples, int centerHz, int sampleRate, int generatorHz, bool image)
{
    const int count = samples.size() / 4;
    const double offsetHz = generatorHz - centerHz;
    QJsonObject result{{QStringLiteral("center_hz"), centerHz}, {QStringLiteral("generator_hz"), generatorHz},
                       {QStringLiteral("offset_hz"), offsetHz}, {QStringLiteral("sample_count"), count}};
    if (offsetHz == 0 || 2 * std::abs(offsetHz) >= sampleRate)
    {
        result.insert(QStringLiteral("tone_status"), offsetHz == 0 ? QStringLiteral("dc") : QStringLiteral("nyquist"));
        return result;
    }

    // Include both DDC filter skirts, outside the span drawn by the interactive spectrum.
    const int limit = size / 2 - 1;
    const double binHz = static_cast<double>(sampleRate) / size;
    const int frames = count / size;
    const double normalization = m_normalization / static_cast<double>(frames);
    std::vector<double> powers(2 * limit + 1);
    for (int frame = 0; frame < frames; ++frame)
    {
        transform(samples.constData() + frame * bytes);
        for (int bin = -limit; bin <= limit; ++bin)
        {
            powers[bin + limit] += power(bin);
        }
    }

    int clipped = 0;
    for (int index = 0; index < count; ++index)
    {
        const auto [i, q] = sampleAt(samples, index);
        clipped += i == -fullScale || i == fullScale - 1 || q == -fullScale || q == fullScale - 1;
    }
    result.insert(QStringLiteral("clip_count"), clipped);

    // Reuse the FFT search and the phase-slope/complex-correlation fit used to
    // reconstruct internal carriers. Search only near the configured generator.
    const auto peaks = findPeaks(powers, limit, binHz, normalization, offsetHz);
    const auto candidate = std::ranges::find_if(peaks, [=](const Spur& spur) {
        return std::abs(spur.offsetHz - offsetHz) <= carrierSearchHz;
    });
    const auto localFloor = [&](double offset) {
        const int center = std::clamp(static_cast<int>(std::lround(offset / binHz)), -limit, limit);
        std::vector<double> background;
        for (int bin = std::max(-limit, center - 32); bin <= std::min(limit, center + 32); ++bin)
        {
            if (std::abs(bin - center) > 8)
            {
                background.push_back(powers[bin + limit]);
            }
        }
        const auto median = background.begin() + background.size() / 2;
        std::nth_element(background.begin(), median, background.end());
        return *median * normalization;
    };
    constexpr double spurThreshold = 15.8489319246; // 12 dB above local FFT-bin noise.
    const double toneFloor = localFloor(offsetHz);
    if (candidate == peaks.end())
    {
        result.insert(QStringLiteral("tone_status"), QStringLiteral("below_limit"));
        result.insert(QStringLiteral("limit_dbfs"), decibels(toneFloor * spurThreshold));
        return result;
    }
    const auto carrier = fitCarrier(samples, candidate->offsetHz, sampleRate);
    if (!carrier || std::abs(carrier->offsetHz - offsetHz) > carrierSearchHz)
    {
        result.insert(QStringLiteral("tone_status"), QStringLiteral("unstable"));
        return result;
    }

    constexpr double referencePower = static_cast<double>(fullScale) * fullScale;
    const double signalPower = std::norm(carrier->amplitude) / referencePower;
    result.insert(QStringLiteral("tone_status"), QStringLiteral("measured"));
    result.insert(QStringLiteral("actual_hz"), centerHz + carrier->offsetHz);
    result.insert(QStringLiteral("signal_dbfs"), decibels(signalPower));
    result.insert(QStringLiteral("snr_db"), toneFloor > 0 ? decibels(signalPower / toneFloor) : QJsonValue());
    if (image && clipped == 0)
    {
        // The conjugate image is evaluated at the negative of the fitted offset.
        // Using that frequency avoids detuning the image by the generator's error.
        const Complex mixer = carrierStep(carrier->offsetHz, sampleRate);
        Complex reference(1, 0);
        Complex amplitude{};
        for (int index = 0; index < count; ++index)
        {
            const auto [i, q] = sampleAt(samples, index);
            amplitude += Complex(i, q) * reference;
            reference *= mixer;
        }
        const double mirrorPower = std::norm(amplitude / static_cast<double>(count)) / referencePower;
        const double mirrorLimit = localFloor(-carrier->offsetHz) * spurThreshold;
        result.insert(QStringLiteral("mirror_hz"), centerHz - carrier->offsetHz);
        if (mirrorPower > mirrorLimit && mirrorPower > 0)
        {
            result.insert(QStringLiteral("mirror_dbfs"), decibels(mirrorPower));
            result.insert(QStringLiteral("irr_db"), decibels(signalPower / mirrorPower));
        }
        else if (mirrorLimit > 0)
        {
            result.insert(QStringLiteral("mirror_limit_dbfs"), decibels(mirrorLimit));
            result.insert(QStringLiteral("irr_lower_db"), decibels(signalPower / mirrorLimit));
        }
    }
    return result;
}
