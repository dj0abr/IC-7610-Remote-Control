#include "main-control.hpp"

#include <QDebug>
#include <QSettings>
#include <QVariantMap>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <exception>
#include <numeric>
#include <liquid.h>
#include <stdexcept>
#include <type_traits>
#include <utility>

using namespace std::chrono_literals;

namespace
{
constexpr auto latchTimeout = 5min;
constexpr auto streamLease = 1s;
constexpr auto streamStartTimeout = 4s;
constexpr int txStatusPollAttempts = 3;
constexpr int rxGuideStatusPollAttempts = 5;
static_assert(kmcontrol::rtty::tx_sample_rate == icom::txAudioRate);
using RadioStatus = ft8multi::RadioReport::Status;

std::vector<float> resampleFtAudio(std::span<const ft8multi::Sample> wave)
{
    constexpr int inputCount = 3;
    constexpr int outputCount = 4;
    static_assert(ft8multi::sample_rate * outputCount == icom::txAudioRate * inputCount);
    using Resampler = std::unique_ptr<std::remove_pointer_t<rresamp_rrrf>, decltype(&rresamp_rrrf_destroy)>;
    const Resampler resampler(rresamp_rrrf_create_kaiser(outputCount, inputCount, 16, 0.48f, 80.0f),
                              rresamp_rrrf_destroy);
    if (!resampler)
    {
        throw std::runtime_error("FT-TX-Resampler nicht verfügbar.");
    }
    rresamp_rrrf_set_scale(resampler.get(), 1.0f);
    const auto groups = (wave.size() + inputCount - 1) / inputCount;
    std::vector<float> pcm(groups * outputCount);
    std::array<float, inputCount> input{};
    std::array<float, outputCount> output{};
    auto position = pcm.begin();
    for (std::size_t i = 0; i < wave.size(); i += inputCount)
    {
        for (std::size_t j = 0; j < input.size(); ++j)
        {
            input[j] = i + j < wave.size() ? wave[i + j] : 0;
        }
        rresamp_rrrf_execute(resampler.get(), input.data(), output.data());
        position = std::copy(output.begin(), output.end(), position);
    }
    return pcm;
}

struct RadioSettingCommands
{
    const char* label;
    int maximum;
    int (icom::LanRadio::*read)();
    void (icom::LanRadio::*write)(int);
};

constexpr std::array<RadioSettingCommands, MainControl::RadioSettingCount> radioSettings{{
    {"Sendeleistung", icom::maxRfPowerLevel, &icom::LanRadio::rfPower, &icom::LanRadio::setRfPower},
    {"TX-Kompressor", 1, &icom::LanRadio::compressor, &icom::LanRadio::setCompressor},
    {"RX-Vorverstärker", 2, &icom::LanRadio::subPreamp, &icom::LanRadio::setSubPreamp},
}};
}

MainControl::MainControl(QObject* parent)
    : QObject(parent),
      m_timer(new QTimer(this))
{
    m_timer->setTimerType(Qt::PreciseTimer);
    m_timer->setInterval(10);
    connect(m_timer, &QTimer::timeout, this, &MainControl::updateRadio);
}

void MainControl::start(const QString& address, quint64 session)
{
    stop();
    if (address != m_address)
    {
        m_usbFilterBeforeFt.reset();
    }
    m_address = address;
    m_session = session;
    const auto protection = QSettings{}.value(QString::fromLatin1(rxProtectionKey)).toMap();
    m_rxGuideLocked = !protection.isEmpty() && protection.value(QStringLiteral("radio")).toString() == m_address;
    m_completedRevision = 0;
    m_clock.start();
    m_nextRead = 0;
    m_nextPttRead = 0;
    m_nextMainModeRead = 0;
    m_retryAfter = 0;
    m_timer->start();
    emit statusChanged(m_session, 0, QStringLiteral("MAIN: LAN-CI-V verbinden …"));
    reportTx(QStringLiteral("offline"), false, QStringLiteral("LAN verbinden …"));
}

void MainControl::stop()
{
    m_timer->stop();
    const QString rxError = restoreSubAfterMeasurement();
    if (!rxError.isEmpty())
    {
        qWarning().noquote() << rxError;
    }
    const bool restoreVoiceMode = m_receiveMode != ReceiveMode::Voice || m_mainModePending || m_usbFilterBeforeFt;
    m_receiveMode = ReceiveMode::Voice;
    if (m_radio)
    {
        m_radio->releasePtt();
        if (restoreVoiceMode)
        {
            try
            {
                if (!m_radio->transmitting())
                {
                    applyMainMode();
                }
            }
            catch (const std::exception& error)
            {
                qWarning("MAIN-Betriebsart beim Trennen: %s", error.what());
            }
        }
    }
    m_radio.reset();
    dropStreamTx(QStringLiteral("Funkgerät getrennt."));
    m_requested.reset();
    if (m_digitalTx)
    {
        emit digitalTxReported(m_session, m_digitalTx->token,
                               {m_digitalTx->playback.id, RadioStatus::Failed, {}, "Funkgerät getrennt."});
        m_digitalTx.reset();
    }
    m_radioSettings = {};
    m_sideband.reset();
    m_mainModePending = false;
    m_micGainDue.reset();
    m_lastFrequency = 0;
    m_ownedTx = 0;
    m_externalTx = false;
    m_txPhase.clear();
}

void MainControl::pttInput(quint64 session, quint32 id, const QString& action, bool latched)
{
    const std::lock_guard lock(m_txMutex);
    if (action == QStringLiteral("start"))
    {
        m_input = {session, {id, latched}, Clock::now() + 750ms, {}, {}};
    }
    else if (session == m_input.session && id == m_input.ptt.id)
    {
        if (action == QStringLiteral("stop"))
        {
            m_input = {};
        }
        else if (Clock::now() < m_input.lease)
        {
            m_input.lease = Clock::now() + 750ms;
        }
    }
}

void MainControl::txAudioInput(quint64 session, quint32 id, QByteArray pcm)
{
    const std::lock_guard lock(m_txMutex);
    const auto now = Clock::now();
    if (session != m_input.session || id != m_input.ptt.id || now >= m_input.lease)
    {
        return;
    }
    m_input.lastAudio = now;
    if (m_input.frames.size() == 4)
    {
        m_input.frames.pop_front();
    }
    m_input.frames.push_back(std::move(pcm));
}

void MainControl::cancelPtt()
{
    const std::lock_guard lock(m_txMutex);
    m_input = {};
}

bool MainControl::openStreamTx(quint64 session, quint32 id, qint64 dialHz, icom::Sideband sideband,
                              StreamEncoder encoder)
{
    const std::lock_guard lock(m_txMutex);
    if (m_streamRequest)
    {
        return false;
    }
    const auto now = Clock::now();
    const bool sstv = std::holds_alternative<std::unique_ptr<kmcontrol::sstv::Encoder>>(encoder);
    m_streamRequest = StreamRequest{session, id, dialHz, sideband, now + streamLease, now + streamStartTimeout, sstv};
    m_streamEncoder = std::move(encoder);
    return true;
}

std::optional<std::string> MainControl::writeRttyTx(quint64 session, quint32 id, std::string_view text, bool finish)
{
    const std::lock_guard lock(m_txMutex);
    if (!m_streamRequest || m_streamRequest->session != session || m_streamRequest->id != id ||
        m_streamRequest->sstv || m_streamRequest->cancelled || Clock::now() >= m_streamRequest->lease)
    {
        return std::nullopt;
    }
    auto& encoder = std::get<std::unique_ptr<kmcontrol::rtty::Encoder>>(m_streamEncoder);
    auto accepted = encoder->enqueue(text);
    if (accepted && finish)
    {
        encoder->finish();
    }
    return accepted;
}

void MainControl::controlStreamTx(quint64 session, quint32 id, bool stop)
{
    const std::lock_guard lock(m_txMutex);
    if (m_streamRequest && m_streamRequest->session == session && m_streamRequest->id == id)
    {
        const auto now = Clock::now();
        if (stop)
        {
            m_streamRequest->cancelled = true;
        }
        else if (!m_streamRequest->cancelled && now < m_streamRequest->lease)
        {
            m_streamRequest->lease = now + streamLease;
        }
    }
}

void MainControl::dropStreamTx(const QString& error)
{
    std::optional<StreamRequest> request;
    {
        const std::lock_guard lock(m_txMutex);
        request = std::exchange(m_streamRequest, std::nullopt);
        m_streamEncoder = {};
    }
    m_streamKeyed = false;
    m_streamDrainUntil = {};
    m_lastSstvTxRow.reset();
    if (request)
    {
        emit streamTxChanged(request->session, request->id, request->sstv, false, error);
    }
}

void MainControl::finishStreamTx(const QString& error)
{
    if (m_streamKeyed)
    {
        finishTx();
    }
    dropStreamTx(error);
}

bool MainControl::processStreamTx(Clock::time_point now, bool settingWritePending)
{
    std::optional<StreamRequest> request;
    {
        const std::lock_guard lock(m_txMutex);
        request = m_streamRequest;
    }
    if (!request || request->session != m_session)
    {
        return false;
    }
    const auto streamError = [mode = request->sstv ? QStringLiteral("SSTV") : QStringLiteral("RTTY")](QString text) {
        return text.arg(mode);
    };
    const auto active = [this] {
        const std::lock_guard lock(m_txMutex);
        return !m_streamRequest->cancelled && Clock::now() < m_streamRequest->lease;
    };
    if (request->cancelled || now >= request->lease)
    {
        const auto error = request->cancelled
            ? (request->sstv ? QStringLiteral("SSTV-Sendung gestoppt.") : QString())
            : streamError(QStringLiteral("%1-Verbindung unterbrochen."));
        finishStreamTx(error);
        return true;
    }
    if (!m_streamKeyed)
    {
        if (now >= request->startDeadline)
        {
            finishStreamTx(streamError(QStringLiteral("%1-TX nicht bereit.")));
            return true;
        }
        if (settingWritePending || m_requested)
        {
            return false;
        }
        QString error;
        if (!m_radio->txAudioReady() || m_ownedTx || currentPtt().id || m_externalTx ||
            m_receiveMode != ReceiveMode::Data)
        {
            error = QStringLiteral("TX ist belegt oder nicht bereit.");
        }
        else if (m_radio->transmitting())
        {
            error = QStringLiteral("Der IC-7610 sendet bereits.");
        }
        else if (static_cast<qint64>(m_radio->mainFrequency()) != request->dialHz)
        {
            error = QStringLiteral("MAIN wurde umgestimmt.");
        }
        else if (!m_radio->digitalTxMode(request->sideband))
        {
            error = streamError(QStringLiteral("%1-TX erfordert das gewählte Seitenband mit DATA1 und ausgeschaltetes Split."));
        }
        if (!error.isEmpty())
        {
            finishStreamTx(error);
            return true;
        }

        if (!active())
        {
            return true;
        }
        m_streamKeyed = true;
        reportTx(QStringLiteral("starting"), true);
        m_radio->setPtt(true);
        if (!m_radio->transmitting())
        {
            finishStreamTx(QStringLiteral("Der IC-7610 hat TX nicht bestätigt."));
            return true;
        }
        now = Clock::now();
        m_txDeadline = now + latchTimeout;
        m_nextAudio = now;
        m_nextTxStatus = now + 1s;
        reportTx(QStringLiteral("tx"), true);
        emit streamTxChanged(request->session, request->id, request->sstv, true, {});
    }

    if (now >= m_txDeadline)
    {
        finishStreamTx(streamError(QStringLiteral("%1-TX nach fünf Minuten beendet.")));
        return true;
    }
    if (m_streamDrainUntil != Clock::time_point{})
    {
        if (now >= m_streamDrainUntil)
        {
            finishStreamTx();
        }
        return true;
    }
    if (now >= m_nextAudio)
    {
        if (now - m_nextAudio > 75ms)
        {
            finishStreamTx(streamError(QStringLiteral("%1-Audiostrom unterbrochen.")));
            return true;
        }

        std::array<qint16, icom::txAudioBytes / sizeof(qint16)> samples{};
        std::size_t count;
        std::optional<unsigned> row;
        {
            const std::lock_guard lock(m_txMutex);
            if (request->sstv)
            {
                auto& encoder = std::get<std::unique_ptr<kmcontrol::sstv::Encoder>>(m_streamEncoder);
                count = encoder->read(samples.data(), samples.size());
                constexpr auto radioBufferSamples = icom::txAudioRate * icom::txAudioBuffer.count() / 1000;
                // The samples in this packet and the radio's buffer still have to play.
                row = encoder->imageRow(count + radioBufferSamples);
            }
            else
            {
                count = std::get<std::unique_ptr<kmcontrol::rtty::Encoder>>(m_streamEncoder)->read(samples);
            }
        }
        if (!active())
        {
            return true;
        }
        if (count)
        {
            std::array<char, icom::txAudioBytes> packet{};
            for (std::size_t i = 0; i < count; ++i)
            {
                qToLittleEndian(samples[i], packet.data() + i * sizeof(samples[i]));
            }
            m_radio->sendTxAudio(packet);
            m_nextAudio += 20ms;
            if (row && row != m_lastSstvTxRow)
            {
                m_lastSstvTxRow = row;
                emit sstvTxProgress(request->session, request->id, *row);
            }
        }
        if (count < samples.size())
        {
            m_streamDrainUntil = m_nextAudio + icom::txAudioBuffer;
            return true;
        }
    }
    if (now >= m_nextTxStatus)
    {
        if (!m_radio->transmitting())
        {
            finishStreamTx(QStringLiteral("Der IC-7610 hat TX beendet."));
            return true;
        }
        m_nextTxStatus = now + 1s;
    }
    else if (now >= m_nextTxMeter)
    {
        const auto budget = std::min(icom::txMeterTimeout,
            std::chrono::floor<std::chrono::milliseconds>(m_nextAudio - Clock::now() - 2ms));
        if (budget >= 7ms)
        {
            updateTxMeters(now, budget);
        }
    }
    return true;
}

void MainControl::cancelPtt(quint32 id)
{
    const std::lock_guard lock(m_txMutex);
    if (m_input.session == m_session && m_input.ptt.id == id)
    {
        m_input = {};
    }
}

MainControl::PttRequest MainControl::currentPtt()
{
    const std::lock_guard lock(m_txMutex);
    const auto now = Clock::now();
    if (m_input.session != m_session || now >= m_input.lease || now - m_input.lastAudio > 320ms)
    {
        return {};
    }
    return m_input.ptt;
}

void MainControl::reportTx(const QString& phase, bool ready, const QString& text, const QString& cause)
{
    if (phase != m_txPhase || ready != m_txReady || text != m_txText)
    {
        for (auto& setting : m_radioSettings)
        {
            if (phase != QStringLiteral("rx"))
            {
                setting.requested.reset();
            }
            else if (phase != m_txPhase)
            {
                setting.nextRead = 0;
            }
        }
        if (phase != m_txPhase)
        {
            m_nextRxMeter = 0;
            m_pendingPo.reset();
            m_nextTxMeter = Clock::time_point{};
        }
        m_txPhase = phase;
        m_txReady = ready;
        m_txText = text;
        emit txChanged(m_session, phase, ready, text, cause);
    }
}

void MainControl::finishTx(const QString& text)
{
    cancelPtt(m_ownedTx);
    reportTx(QStringLiteral("ending"), false);
    m_radio->setPtt(false);
    if (m_radio->transmitting())
    {
        m_radio->setPtt(false);
        if (m_radio->transmitting())
        {
            throw std::runtime_error("RX wurde vom IC-7610 nicht bestätigt.");
        }
    }
    m_ownedTx = 0;
    m_externalTx = false;
    reportTx(QStringLiteral("rx"), m_radio->txAudioReady(), text);
}

void MainControl::updateTxMeters(Clock::time_point now, std::chrono::milliseconds timeout)
{
    if (now < m_nextTxMeter)
    {
        return;
    }
    if (m_pendingPo)
    {
        const auto swr = m_radio->readTxMeter(icom::TxMeter::Swr, timeout);
        emit txMetersChanged(m_session, *m_pendingPo, swr.value_or(-1));
        m_pendingPo.reset();
        m_nextTxMeter = now + 180ms;
        return;
    }

    const auto power = m_radio->readTxMeter(icom::TxMeter::OutputPower, timeout);
    if (power && *power > 0)
    {
        // Read SWR on the following tick, while this transmission has RF output.
        m_pendingPo = *power;
        return;
    }
    emit txMetersChanged(m_session, power.value_or(-1), -1);
    m_nextTxMeter = now + 180ms;
}

void MainControl::scheduleDigitalTx(quint64 session, quint64 token, qint64 dialHz,
                                    ft8multi::Playback playback)
{
    if (session != m_session || !m_timer->isActive() || m_digitalTx || m_ownedTx || !m_radio ||
        !playback.frame || playback.frame->samples.empty() || m_cancelDigitalId.load() == token)
    {
        emit digitalTxReported(session, token, {playback.id, RadioStatus::Failed, {}, "FT-TX nicht verfügbar."});
        return;
    }
    try
    {
        // The frame already contains the sum of all FT streams for this slot.
        auto pcm = resampleFtAudio(playback.frame->samples);
        const auto utc = ft8multi::Time::clock::now();
        const auto steady = Clock::now();
        const auto packetAt = steady + (playback.audio_start - utc) - icom::txAudioBuffer;
        const auto deadline = steady + (playback.ptt_deadline - utc);
        m_digitalTx = DigitalTx{token, dialHz, std::move(playback), packetAt, deadline, std::move(pcm)};
    }
    catch (const std::exception& error)
    {
        emit digitalTxReported(session, token, {playback.id, RadioStatus::Failed, {}, error.what()});
    }
}

void MainControl::finishDigitalTx(RadioStatus status, std::string detail)
{
    const auto token = m_digitalTx->token;
    const auto id = m_digitalTx->playback.id;
    if (m_digitalTx->keyed)
    {
        finishTx();
    }
    m_digitalTx.reset();
    emit digitalTxReported(m_session, token, {id, status, {}, std::move(detail)});
}

bool MainControl::processDigitalTx(Clock::time_point now, bool settingWritePending)
{
    if (!m_digitalTx)
    {
        return false;
    }
    auto& job = *m_digitalTx;
    const auto cancelled = [this, &job] { return m_cancelDigitalId.load() == job.token; };
    const auto latestPacket = job.packetAt + (job.playback.latest_audio_start - job.playback.audio_start);
    if (cancelled() || now >= job.deadline)
    {
        finishDigitalTx(RadioStatus::Failed, cancelled() ? "FT-TX abgebrochen." : "PTT-Zeitlimit erreicht.");
        return true;
    }
    const auto utc = ft8multi::Time::clock::now();
    const auto offset = (job.playback.ptt_deadline - utc) - (job.deadline - now);
    if (offset < -150ms || offset > 150ms)
    {
        finishDigitalTx(RadioStatus::Failed, "UTC-Uhr hat sich geändert.");
        return true;
    }
    if (!job.keyed)
    {
        std::string detail;
        if (now > latestPacket)
        {
            detail = "FT-Sendefenster verpasst.";
        }
        else if (currentPtt().id || m_ownedTx || m_externalTx || m_requested || settingWritePending ||
                 !m_radio->txAudioReady())
        {
            detail = "TX ist belegt oder nicht bereit.";
        }
        else if (static_cast<qint64>(m_radio->mainFrequency()) != job.dialHz)
        {
            detail = "MAIN wurde umgestimmt.";
        }
        else if (m_receiveMode != ReceiveMode::Ft || !m_radio->digitalTxMode(icom::Sideband::Usb))
        {
            detail = "FT-TX erfordert MAIN in USB-D1 und ausgeschaltetes Split.";
        }
        else if (!m_usbFilterBeforeFt || m_radio->mainIfFilterWidthCode() != icom::maxSsbIfFilterWidthCode ||
                 m_radio->mainTwinPbt() != icom::centeredTwinPbt)
        {
            detail = "MAIN-USB-Filter ist für FT noch nicht auf 3,6 kHz.";
        }
        else if (m_radio->transmitting())
        {
            detail = "Der IC-7610 sendet bereits.";
        }
        else if (cancelled() || Clock::now() > latestPacket)
        {
            detail = "FT-TX abgebrochen oder Sendefenster verpasst.";
        }
        if (!detail.empty())
        {
            finishDigitalTx(RadioStatus::Failed, std::move(detail));
            return true;
        }

        job.keyed = true;
        reportTx(QStringLiteral("starting"), true);
        m_radio->setPtt(true);
        if (!m_radio->transmitting())
        {
            finishDigitalTx(RadioStatus::Failed, "Der IC-7610 hat TX nicht bestätigt.");
            return true;
        }
        m_nextAudio = job.packetAt;
        m_nextTxStatus = job.packetAt + 1s;
        reportTx(QStringLiteral("tx"), true);
        now = Clock::now();
        if (cancelled() || now >= job.deadline)
        {
            finishDigitalTx(RadioStatus::Failed, "PTT wurde außerhalb des Sendefensters bestätigt.");
            return true;
        }
    }

    if (job.position == job.pcm.size())
    {
        if (now >= m_nextAudio + icom::txAudioBuffer)
        {
            finishDigitalTx(RadioStatus::Completed);
        }
        return true;
    }
    if (now >= m_nextAudio)
    {
        ft8multi::Time firstAudio{};
        if (!job.started)
        {
            firstAudio = ft8multi::Time::clock::now() + icom::txAudioBuffer;
            if (firstAudio < job.playback.audio_start)
            {
                m_nextAudio = now + (job.playback.audio_start - firstAudio);
                return true;
            }
            const auto prefix = ft8multi::playback_offset(job.playback, firstAudio);
            if (!prefix)
            {
                finishDigitalTx(RadioStatus::Failed, "FT-Audio konnte nicht rechtzeitig beginnen.");
                return true;
            }
            job.position = (*prefix * icom::txAudioRate + ft8multi::sample_rate - 1) / ft8multi::sample_rate;
            m_nextAudio = now;
        }
        else if (now - m_nextAudio > 75ms)
        {
            finishDigitalTx(RadioStatus::Failed, "FT-Audiostrom unterbrochen.");
            return true;
        }
        if (cancelled())
        {
            finishDigitalTx(RadioStatus::Failed, "FT-TX abgebrochen.");
            return true;
        }

        const auto count = std::min(icom::txAudioBytes / sizeof(qint16), job.pcm.size() - job.position);
        std::array<char, icom::txAudioBytes> packet{};
        const float gain = m_ftTxLevel.load() / 100.0f;
        for (std::size_t i = 0; i < count; ++i)
        {
            const auto sample = std::lround(job.pcm[job.position + i] * gain);
            const auto value = static_cast<qint16>(std::clamp(sample, -32768L, 32767L));
            qToLittleEndian(value, packet.data() + i * sizeof(value));
        }
        m_radio->sendTxAudio(packet);
        job.position += count;
        m_nextAudio += 20ms;
        if (!job.started)
        {
            job.started = true;
            emit digitalTxReported(m_session, job.token, {job.playback.id, RadioStatus::Started, firstAudio, {}});
        }
    }
    if (now >= m_nextTxStatus)
    {
        if (!m_radio->transmitting())
        {
            finishDigitalTx(RadioStatus::Failed, "Der IC-7610 hat TX beendet.");
        }
        m_nextTxStatus = now + 1s;
    }
    else if (now >= m_nextTxMeter)
    {
        const auto remaining = std::min(m_nextAudio, job.deadline) - Clock::now() - 2ms;
        const auto budget = std::min(icom::txMeterTimeout, std::chrono::floor<std::chrono::milliseconds>(remaining));
        if (budget >= 7ms)
        {
            updateTxMeters(now, budget);
        }
    }
    return true;
}

bool MainControl::processTx(Clock::time_point now, bool settingWritePending)
{
    const auto request = currentPtt();
    const auto id = request.id;
    if (m_ownedTx)
    {
        if (now >= m_txDeadline)
        {
            finishTx(QStringLiteral("Rast-PTT nach fünf Minuten beendet."));
            return true;
        }
        if (id != m_ownedTx)
        {
            finishTx();
            return true;
        }
        if (now >= m_nextAudio)
        {
            QByteArray pcm(icom::txAudioBytes, '\0');
            {
                const std::lock_guard lock(m_txMutex);
                if (m_input.session == m_session && m_input.ptt.id == id && !m_input.frames.empty())
                {
                    pcm = std::move(m_input.frames.front());
                    m_input.frames.pop_front();
                }
            }
            if (currentPtt().id == id)
            {
                m_radio->sendTxAudio({pcm.constData(), static_cast<std::size_t>(pcm.size())});
            }
            m_nextAudio += 20ms;
            if (m_nextAudio <= now)
            {
                m_nextAudio = now + 20ms;
            }
        }
        if (now >= m_nextTxStatus)
        {
            if (!m_radio->transmitting())
            {
                finishTx(QStringLiteral("Der IC-7610 hat TX beendet."));
            }
            m_nextTxStatus = now + 1s;
        }
        else if (now >= m_nextTxMeter)
        {
            // Use only the time left before the next audio packet, with a scheduling margin.
            const auto meterStart = Clock::now();
            const auto budget = std::min(icom::txMeterTimeout,
                std::chrono::floor<std::chrono::milliseconds>(m_nextAudio - meterStart - 2ms));
            if (budget >= 7ms && currentPtt().id == id)
            {
                updateTxMeters(meterStart, budget);
            }
        }
        return true;
    }
    if (!id || m_requested || settingWritePending || !m_radio->txAudioReady())
    {
        return false;
    }
    if (m_radio->transmitting())
    {
        cancelPtt(id);
        m_externalTx = true;
        reportTx(QStringLiteral("tx"), false, QStringLiteral("TX am Funkgerät"));
        return true;
    }
    if (m_receiveMode != ReceiveMode::Voice || !m_radio->voiceTxMode())
    {
        cancelPtt(id);
        reportTx(QStringLiteral("rx"), true, QStringLiteral("Für den Test SSB ohne DATA und ohne Split wählen."));
        return true;
    }
    if (currentPtt().id != id)
    {
        return true;
    }

    m_ownedTx = id;
    m_txDeadline = request.latched ? Clock::now() + latchTimeout : Clock::time_point::max();
    reportTx(QStringLiteral("starting"), true);
    m_radio->setPtt(true);
    if (currentPtt().id != id)
    {
        finishTx();
    }
    else if (m_radio->transmitting())
    {
        m_nextAudio = Clock::now();
        m_nextTxStatus = m_nextAudio + 1s;
        reportTx(QStringLiteral("tx"), true);
    }
    else
    {
        finishTx();
    }
    return true;
}

void MainControl::tune(qint64 lowHz, qint64 highHz, quint64 revision)
{
    if (m_timer->isActive())
    {
        m_requested = TuneRequest{lowHz, highHz, revision};
    }
}

void MainControl::confirmZeroRfPower()
{
    auto& power = m_radioSettings[RfPower];
    power.requested.reset();
    m_radio->zeroRfPowerOnBothReceivers();
    power = {};
    emit radioSettingChanged(m_session, RfPower, 0, {});
}

void MainControl::setRxProtection(quint64 session, int id, bool enable)
{
    QSettings settings;
    const auto key = QString::fromLatin1(rxProtectionKey);
    settings.sync();
    bool locked = settings.contains(key);
    const auto saved = settings.value(key).toMap();
    int antenna = -1;
    QString error;
    try
    {
        if (session != m_session || !m_radio || m_radio->transmitting(icom::rxCivAttempts))
        {
            throw std::runtime_error("Das Funkgerät muss sich im bestätigten Empfang befinden.");
        }
        if (locked && saved.value(QStringLiteral("radio")).toString() != m_address)
        {
            throw std::runtime_error("Die gespeicherte Sendesperre gehört zu einer anderen Funkgeräteadresse.");
        }
        if (enable)
        {
            // Save the previous hardware state before attempting any CI-V write.
            const bool inhibited = m_radio->txInhibit();
            if (!locked)
            {
                settings.setValue(key, QVariantMap{{QStringLiteral("radio"), m_address},
                                                     {QStringLiteral("inhibited"), inhibited}});
                settings.sync();
                if (settings.status() != QSettings::NoError)
                {
                    throw std::runtime_error("Der Zustand der Sendesperre konnte nicht gespeichert werden.");
                }
                locked = true;
            }
            if (!inhibited)
            {
                m_radio->setTxInhibit(true);
            }
            if (!m_radio->txInhibit())
            {
                throw std::runtime_error("TX Inhibit wurde vom IC-7610 nicht bestätigt.");
            }
            confirmZeroRfPower();
            antenna = m_radio->subAntenna();
        }
        else if (locked)
        {
            const bool original = saved.value(QStringLiteral("inhibited")).toBool();
            if (m_radio->txInhibit() != original)
            {
                m_radio->setTxInhibit(original);
            }
            if (m_radio->txInhibit() != original)
            {
                throw std::runtime_error("Der vorherige Zustand von TX Inhibit wurde nicht bestätigt.");
            }
            settings.remove(key);
            settings.sync();
            if (settings.status() != QSettings::NoError)
            {
                throw std::runtime_error("Der Zustand der Sendesperre konnte nicht gespeichert werden.");
            }
            locked = false;
        }
    }
    catch (const std::exception& exception)
    {
        qWarning("CI-V RX-Sendeschutz: %s", exception.what());
        error = enable
            ? QStringLiteral("Der IC-7610 hat die Sendesperre und 0 % RF POWER für MAIN und SUB nicht vollständig bestätigt.")
            : QStringLiteral("Der Sendeschutz konnte nicht zurückgesetzt werden. Bitte erneut versuchen.");
    }
    if (session == m_session)
    {
        const auto protection = settings.value(key).toMap();
        m_rxGuideLocked = locked && protection.value(QStringLiteral("radio")).toString() == m_address;
    }
    emit rxProtectionChanged(id, locked, antenna, error);
}

void MainControl::prepareRxMeasurement(quint64 session, int id)
{
    if (session != m_session)
    {
        return;
    }
    m_rxPower50MHz.reset();
    int antenna = -1;
    QString error;
    try
    {
        if (!m_radio || m_radio->transmitting(icom::rxCivAttempts))
        {
            error = QStringLiteral("Das Funkgerät muss sich im bestätigten Empfang befinden.");
        }
        else
        {
            if (!m_radio->txInhibit())
            {
                throw std::runtime_error("TX Inhibit ist ausgeschaltet.");
            }
            confirmZeroRfPower();
            antenna = m_radio->subAntenna();
        }
    }
    catch (const std::exception& exception)
    {
        qWarning("CI-V RX-Messung: %s", exception.what());
        error = QStringLiteral("Sendesperre, 0 % RF POWER oder SUB-Antenneneingang konnten nicht bestätigt werden.");
    }
    emit rxMeasurementPrepared(session, id, antenna, error);
}

void MainControl::configureRxMeasurement(quint64 session, int id, int step, int centerHz, int antenna, int preamp)
{
    if (session != m_session)
    {
        return;
    }
    QString error;
    bool unsupported = false;
    try
    {
        if (!m_radio || m_radio->transmitting(icom::rxCivAttempts))
        {
            error = QStringLiteral("Das Funkgerät muss sich im bestätigten Empfang befinden.");
        }
        else if (!m_radio->txInhibit())
        {
            error = QStringLiteral("Die Sendesperre am IC-7610 ist nicht mehr aktiv.");
        }
        else if (m_rxOriginal && m_rxSeriesId != id)
        {
            error = QStringLiteral("Eine RX-Messung läuft noch.");
        }
        else if (m_radio->subFrequency() != static_cast<std::uint64_t>(centerHz))
        {
            error = QStringLiteral("Die SUB-Frequenz hat sich während der Messung geändert.");
        }
        else
        {
            // The radio distinguishes the HF and 50 MHz RF POWER settings.
            const bool power50MHz = centerHz >= 50'000'000;
            if (m_rxPower50MHz != power50MHz)
            {
                try
                {
                    confirmZeroRfPower();
                    m_rxPower50MHz = power50MHz;
                }
                catch (const std::exception& exception)
                {
                    qWarning("CI-V RF POWER: %s", exception.what());
                    emit rxMeasurementConfigured(session, id, step, false,
                        QStringLiteral("0 % RF POWER wurde auf dem Messband nicht für MAIN und SUB bestätigt."));
                    return;
                }
            }

            const int currentAntenna = m_radio->subAntenna();
            if (!m_rxOriginal)
            {
                m_rxOriginal = RxOriginal{centerHz, currentAntenna, m_radio->subRxSettings(centerHz),
                                          m_radio->subLevelSettings()};
                m_radioSettings[Preamp].requested.reset();
                m_rxSeriesId = id;
            }
            if (currentAntenna != antenna)
            {
                m_radio->setSubAntenna(antenna);
                if (m_radio->subAntenna() != antenna)
                {
                    throw std::runtime_error("Der SUB-Antenneneingang wurde nicht bestätigt.");
                }
            }

            const icom::SubRxSettings desired{preamp, 0, false, false};
            try
            {
                m_radio->setSubRxSettings(centerHz, desired);
                unsupported = m_radio->subRxSettings(centerHz) != desired;
            }
            catch (const icom::CivRejected&)
            {
                unsupported = true;
            }

            if (!unsupported)
            {
                try
                {
                    const icom::SubLevelSettings desiredLevel{255, 0};
                    m_radio->setSubLevelSettings(desiredLevel);
                    if (m_radio->subLevelSettings() != desiredLevel)
                    {
                        throw std::runtime_error("RF GAIN oder AGC weicht vom Sollwert ab.");
                    }
                }
                catch (const std::exception& exception)
                {
                    qWarning("CI-V RX-Pegel: %s", exception.what());
                    error = QStringLiteral("RF GAIN Maximum und AGC Aus wurden für SUB nicht bestätigt. Bitte SUB auf SSB stellen und erneut versuchen.");
                }
            }
        }
    }
    catch (const std::exception& exception)
    {
        qWarning("CI-V RX-Messung: %s", exception.what());
        error = QStringLiteral("SUB-Einstellungen konnten nicht über CI-V bestätigt werden.");
    }
    emit rxMeasurementConfigured(session, id, step, unsupported, error);
}

QString MainControl::restoreSubAfterMeasurement()
{
    const auto original = std::exchange(m_rxOriginal, std::nullopt);
    m_rxSeriesId = 0;
    m_rxRestorePending = false;
    if (!original)
    {
        return {};
    }
    try
    {
        if (m_radio && !m_radio->transmitting(icom::rxCivAttempts) &&
            m_radio->subFrequency() == static_cast<std::uint64_t>(original->centerHz))
        {
            bool frontEndRestored = false;
            try
            {
                if (m_radio->subAntenna() != original->antenna)
                {
                    m_radio->setSubAntenna(original->antenna);
                }
                m_radio->setSubRxSettings(original->centerHz, original->settings);
                frontEndRestored = m_radio->subRxSettings(original->centerHz) == original->settings &&
                                   m_radio->subAntenna() == original->antenna;
            }
            catch (const std::exception& exception)
            {
                qWarning("CI-V RX-Messung: %s", exception.what());
            }
            m_radio->setSubLevelSettings(original->level);
            const bool levelRestored = m_radio->subLevelSettings() == original->level;
            if (frontEndRestored && levelRestored)
            {
                return {};
            }
        }
    }
    catch (const std::exception& exception)
    {
        qWarning("CI-V RX-Messung: %s", exception.what());
    }
    return QStringLiteral("Die ursprünglichen SUB-Einstellungen konnten nicht wiederhergestellt werden.");
}

void MainControl::finishRxMeasurement(quint64 session, int id)
{
    if (session != m_session)
    {
        return;
    }
    if (m_rxSeriesId == id)
    {
        m_rxRestorePending = true;
    }
    else
    {
        emit rxMeasurementRestored(session, id, {});
    }
}

void MainControl::setRadioSetting(quint64 session, int index, int value)
{
    if (session == m_session && m_radio && m_txPhase == QStringLiteral("rx") &&
        index >= 0 && index < RadioSettingCount && value >= 0 && value <= radioSettings[index].maximum &&
        (index != Compressor || (m_receiveMode == ReceiveMode::Voice && !m_mainModePending)))
    {
        auto& setting = m_radioSettings[index];
        if (setting.value >= 0)
        {
            setting.requested = value;
        }
    }
}

void MainControl::setReceiveMode(quint64 session, icom::Sideband sideband, ReceiveMode mode)
{
    if (session != m_session)
    {
        return;
    }
    if ((m_receiveMode == ReceiveMode::Voice) != (mode == ReceiveMode::Voice))
    {
        auto& compressor = m_radioSettings[Compressor];
        compressor.requested.reset();
        compressor.nextRead = 0;
    }
    m_receiveMode = mode;
    m_sideband = sideband;
    m_mainModePending = true;
    m_nextMainModeRead = 0;
}

void MainControl::applyFtUsbFilter()
{
    const auto previousPreset = m_usbFilterBeforeFt ? std::optional<int>(m_usbFilterBeforeFt->preset) : std::nullopt;
    const int preset = m_radio->setMainSideband(icom::Sideband::Usb, icom::DataMode::Data1, previousPreset);
    if (!m_usbFilterBeforeFt)
    {
        m_usbFilterBeforeFt = UsbFilter{preset, m_radio->mainIfFilterWidthCode(), m_radio->mainTwinPbt()};
    }
    const bool ft = m_receiveMode == ReceiveMode::Ft;
    const int width = ft ? icom::maxSsbIfFilterWidthCode : m_usbFilterBeforeFt->widthCode;
    if (m_radio->mainIfFilterWidthCode() != width)
    {
        if (m_radio->transmitting())
        {
            return;
        }
        m_radio->setMainIfFilterWidthCode(width);
        if (m_radio->mainIfFilterWidthCode() != width)
        {
            throw std::runtime_error("IC-7610 bestätigt die MAIN-USB-Filterbreite nicht.");
        }
    }
    // The radio resets both Twin PBT positions when the IF bandwidth changes.
    const auto& pbt = ft ? icom::centeredTwinPbt : m_usbFilterBeforeFt->twinPbt;
    if (m_radio->mainTwinPbt() != pbt)
    {
        if (m_radio->transmitting())
        {
            return;
        }
        m_radio->setMainTwinPbt(pbt);
        if (m_radio->mainTwinPbt() != pbt)
        {
            throw std::runtime_error("IC-7610 bestätigt MAIN Twin PBT nicht.");
        }
    }
    if (!ft)
    {
        m_usbFilterBeforeFt.reset();
    }
}

void MainControl::applyMainMode()
{
    if (m_receiveMode == ReceiveMode::Ft || m_usbFilterBeforeFt)
    {
        applyFtUsbFilter();
    }
    if (m_receiveMode != ReceiveMode::Ft && !m_usbFilterBeforeFt && m_sideband)
    {
        const auto dataMode = m_receiveMode == ReceiveMode::Data ? icom::DataMode::Data1 : icom::DataMode::Off;
        m_radio->setMainSideband(*m_sideband, dataMode);
    }
}

void MainControl::updateMainMode(qint64 now)
{
    const bool ft = m_receiveMode == ReceiveMode::Ft;
    if (now < m_nextMainModeRead || (!m_mainModePending && !ft && !m_usbFilterBeforeFt))
    {
        return;
    }
    const bool usb = ft || m_sideband == icom::Sideband::Usb;
    const bool data = m_receiveMode != ReceiveMode::Voice;
    try
    {
        const bool checkRequested = m_mainModePending || m_nextMainModeRead == 0;
        applyMainMode();
        m_mainModePending = false;
        m_nextMainModeRead = m_clock.elapsed() + 500;
        if (checkRequested && (ft || (m_sideband && !m_usbFilterBeforeFt)))
        {
            if (!data)
            {
                m_radioSettings[Compressor].nextRead = 0;
            }
            emit sidebandChanged(m_session, usb, data, {});
        }
    }
    catch (const std::exception& error)
    {
        m_mainModePending = true;
        m_nextMainModeRead = m_clock.elapsed() + 1500;
        emit sidebandChanged(m_session, usb, data, QString::fromUtf8(error.what()));
    }
}

void MainControl::bandChanged(quint64 session)
{
    if (session == m_session && m_timer->isActive())
    {
        m_micGainDue = 0;
        for (auto& setting : m_radioSettings)
        {
            setting.nextRead = 0;
        }
    }
}

void MainControl::applyMicGain()
{
    const bool firstAttempt = m_micGainDue == 0;
    m_micGainDue.reset();
    try
    {
        m_radio->setMicGain50Percent();
    }
    catch (const icom::CivRejected& error)
    {
        qWarning("MIC GAIN 50%%: %s", error.what());
    }
    catch (const std::exception& error)
    {
        if (firstAttempt)
        {
            qWarning("MIC GAIN 50%%: %s", error.what());
        }
        m_micGainDue = m_clock.elapsed() + 1500;
    }
}

void MainControl::updateRadioSettings(qint64 now)
{
    // Prioritize writes and perform at most one setting per tick, so TX handling stays responsive.
    auto next = std::ranges::find_if(m_radioSettings, [](const auto& setting) { return setting.requested.has_value(); });
    if (next == m_radioSettings.end())
    {
        next = std::ranges::min_element(m_radioSettings, {}, &SettingState::nextRead);
        if (now < next->nextRead)
        {
            return;
        }
    }

    const auto index = static_cast<int>(next - m_radioSettings.begin());
    const auto& command = radioSettings[index];
    const QString label = QString::fromUtf8(command.label);
    const auto requested = std::exchange(next->requested, std::nullopt);
    QString text;
    if (requested)
    {
        try
        {
            ((*m_radio).*command.write)(*requested);
        }
        catch (const std::exception&)
        {
            text = QStringLiteral("IC-7610 hat die Änderung nicht bestätigt (%1).").arg(label);
        }
    }

    int value = -1;
    // The IC-7610 disables speech compression in SSB-D.
    if (index != Compressor || (m_receiveMode == ReceiveMode::Voice && !m_mainModePending))
    {
        try
        {
            value = ((*m_radio).*command.read)();
        }
        catch (const std::exception&)
        {
            text = QStringLiteral("%1 konnte nicht vom IC-7610 gelesen werden.").arg(label);
        }
    }
    next->nextRead = m_clock.elapsed() + (value >= 0 ? 500 : 1500);
    if (value != next->value || requested || text != next->text)
    {
        next->value = value;
        next->text = text;
        emit radioSettingChanged(m_session, index, value, text);
    }
}

qint64 MainControl::writeFrequency(const TuneRequest& request)
{
    try
    {
        if (request.lowHz != request.highHz)
        {
            const auto current = static_cast<qint64>(m_radio->mainFrequency());
            if (request.matches(current))
            {
                return current;
            }
        }
        const auto target = std::midpoint(request.lowHz, request.highHz);
        return static_cast<qint64>(m_radio->setMainFrequency(static_cast<std::uint64_t>(target)));
    }
    catch (const icom::CivRejected& error)
    {
        emit statusChanged(m_session, request.revision, QString::fromUtf8(error.what()));
        return 0;
    }
}

void MainControl::updateRadio()
{
    const qint64 now = m_clock.elapsed();
    if (!m_radio && now < m_retryAfter)
    {
        return;
    }

    try
    {
        const bool newSession = !m_radio;
        if (newSession)
        {
            auto radio = std::make_unique<icom::LanRadio>(false, m_address.toStdString());
            radio->connectDefault(icom::defaultControlPort, true);
            m_radio = std::move(radio);
            m_rxPower50MHz.reset();
            m_micGainDue = 0;
            m_mainModePending = m_sideband || m_usbFilterBeforeFt;
        }

        m_radio->service();
        const bool micGainDue = m_micGainDue && now >= *m_micGainDue;
        const bool settingWritePending = micGainDue || m_mainModePending || m_rxRestorePending ||
            std::ranges::any_of(m_radioSettings, [](const auto& setting) { return setting.requested.has_value(); });
        if (processDigitalTx(Clock::now(), settingWritePending) ||
            processStreamTx(Clock::now(), settingWritePending) ||
            processTx(Clock::now(), settingWritePending))
        {
            return;
        }
        if (now >= m_nextPttRead || (!m_externalTx && (settingWritePending || m_requested)))
        {
            const int attempts = m_rxGuideLocked ? rxGuideStatusPollAttempts : txStatusPollAttempts;
            m_externalTx = m_radio->transmitting(attempts);
            m_nextPttRead = m_clock.elapsed() + 120;
            if (m_externalTx)
            {
                reportTx(QStringLiteral("tx"), false, QStringLiteral("TX am Funkgerät"));
            }
            else if (m_txPhase != QStringLiteral("rx"))
            {
                const bool ready = m_radio->txAudioReady();
                reportTx(QStringLiteral("rx"), ready,
                         ready ? QString() : QStringLiteral("LAN-TX-Audiokanal nicht verfügbar."));
            }
        }
        if (m_externalTx)
        {
            updateTxMeters(Clock::now());
            return;
        }
        if (m_rxRestorePending)
        {
            const int id = m_rxSeriesId;
            const QString error = restoreSubAfterMeasurement();
            emit rxMeasurementRestored(m_session, id, error);
        }
        if (micGainDue)
        {
            applyMicGain();
        }
        else
        {
            updateRadioSettings(now);
        }
        const bool frequencyDue = m_requested || now >= m_nextRead;
        if (frequencyDue)
        {
            const auto requested = m_requested;
            qint64 frequency = 0;
            if (requested)
            {
                frequency = writeFrequency(*requested);
                m_completedRevision = requested->revision;
                m_requested.reset();
                // A frequency change across bands can select another mode on the radio.
                if (m_receiveMode != ReceiveMode::Voice || (m_sideband && requested->lowHz != requested->highHz))
                {
                    m_mainModePending = true;
                    m_nextMainModeRead = 0;
                }
                if (frequency == 0)
                {
                    // Read the actual setting again after an explicit rejection.
                    m_lastFrequency = 0;
                    m_nextRead = 0;
                    return;
                }
            }
            else if (m_rxGuideLocked)
            {
                // A missed display update must not invalidate the independently checked RX status.
                const auto received = m_radio->tryReadMainFrequency();
                if (!received)
                {
                    m_nextRead = m_clock.elapsed() + 300;
                    return;
                }
                frequency = static_cast<qint64>(*received);
            }
            else
            {
                frequency = static_cast<qint64>(m_radio->mainFrequency());
            }

            m_nextRead = m_clock.elapsed() + 300;
            if (frequency != m_lastFrequency || requested)
            {
                m_lastFrequency = frequency;
                emit frequencyChanged(m_session, m_completedRevision, frequency);
            }
            if (requested)
            {
                const QString status = requested->matches(frequency)
                    ? QStringLiteral("MAIN-Frequenz am IC-7610 bestätigt")
                    : QStringLiteral("IC-7610 meldet abweichende MAIN-Frequenz");
                emit statusChanged(m_session, m_completedRevision, status);
            }
            else if (newSession)
            {
                emit statusChanged(m_session, m_completedRevision, QStringLiteral("MAIN über LAN-CI-V verbunden"));
            }
        }
        if (!micGainDue)
        {
            updateMainMode(now);
        }
        if (!frequencyDue && !settingWritePending && now >= m_nextRxMeter)
        {
            const auto level = m_radio->readMainSMeter();
            m_nextRxMeter = m_clock.elapsed() + 150;
            emit rxMeterChanged(m_session, level.value_or(-1));
        }
    }
    catch (const std::exception& error)
    {
        const bool uncertainTx = m_ownedTx || m_streamKeyed || (m_digitalTx && m_digitalTx->keyed) ||
            m_externalTx || m_txPhase == QStringLiteral("unknown");
        if (m_digitalTx)
        {
            emit digitalTxReported(m_session, m_digitalTx->token,
                                   {m_digitalTx->playback.id, RadioStatus::Failed, {}, error.what()});
            m_digitalTx.reset();
        }
        if (m_ownedTx)
        {
            cancelPtt(m_ownedTx);
        }
        else if (const auto id = currentPtt().id)
        {
            cancelPtt(id);
        }
        if (m_radio)
        {
            qWarning("MAIN-LAN-Sitzung unterbrochen: %s", error.what());
            m_radio->releasePtt();
        }
        dropStreamTx(QString::fromUtf8(error.what()));
        m_ownedTx = 0;
        m_radio.reset();
        for (int index = 0; index < RadioSettingCount; ++index)
        {
            auto& setting = m_radioSettings[index];
            if (setting.value >= 0 || !setting.text.isEmpty())
            {
                emit radioSettingChanged(m_session, index, -1, {});
            }
            setting = {};
        }
        m_micGainDue.reset();
        m_lastFrequency = 0;
        m_nextRead = 0;
        m_nextPttRead = 0;
        m_nextMainModeRead = 0;
        m_retryAfter = m_clock.elapsed() + 1500;
        const quint64 revision = m_requested ? m_requested->revision : m_completedRevision;
        emit statusChanged(m_session, revision, QStringLiteral("MAIN: ") + QString::fromUtf8(error.what()));
        reportTx(uncertainTx ? QStringLiteral("unknown") : QStringLiteral("offline"), false,
                 uncertainTx ? QStringLiteral("RX prüfen · LAN-Verbindung gestört") : QStringLiteral("LAN verbinden …"),
                 QString::fromUtf8(error.what()));
    }
}
