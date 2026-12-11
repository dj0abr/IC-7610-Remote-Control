#pragma once

#include <algorithm>

struct RxScanPlan
{
    static constexpr int minimumHz = 30'000;
    static constexpr int maximumHz = 60'000'000;
    static constexpr int vhfBoundaryHz = 50'000'000;
    static constexpr int preampCount = 3;
    static constexpr int captureSeconds = 2;

    int startHz;
    int stopHz;
    int stepHz;

    bool valid() const { return startHz >= minimumHz && stopHz <= maximumHz && startHz < stopHz && stepHz > 0; }
    int windows() const { return hfWindows() + windowsFor(stopHz - splitHz()); }
    int count() const { return windows() * preampCount; }

    int low(int step) const
    {
        const int window = step / preampCount;
        const int hf = hfWindows();
        return window < hf ? startHz + window * stepHz : splitHz() + (window - hf) * stepHz;
    }

    int high(int step) const
    {
        const int from = low(step);
        const int edge = from < splitHz() ? splitHz() : stopHz;
        return std::min(from + stepHz, edge);
    }
    int preamp(int step) const { return step % preampCount; }

    int center(int step) const
    {
        const int from = low(step);
        const int to = high(step);
        // Where possible, put the tuning frequency outside the measured slice.
        constexpr int dcOffsetHz = 15'000;
        const int middle = from + (to - from) / 2;
        if (to - from + dcOffsetHz <= stepHz / 2)
        {
            const int below = from - dcOffsetHz;
            const int above = to + dcOffsetHz;
            if (below >= minimumHz && (below >= vhfBoundaryHz) == (middle >= vhfBoundaryHz)) return below;
            if (above <= maximumHz && (above >= vhfBoundaryHz) == (middle >= vhfBoundaryHz)) return above;
        }
        return middle;
    }

    bool operator==(const RxScanPlan&) const = default;

private:
    // The IC-7610 uses different front-end and RF POWER settings on 50 MHz.
    int splitHz() const { return std::clamp(vhfBoundaryHz, startHz, stopHz); }
    int hfWindows() const { return windowsFor(splitHz() - startHz); }
    int windowsFor(int widthHz) const { return (widthHz + stepHz - 1) / stepHz; }
};
