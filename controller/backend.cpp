#include "adif-retention.hpp"
#include "ft-adif-path.hpp"
#include "quiet-mode.hpp"
#include "spectrum.hpp"
#include "rx-measurement.hpp"
#include "iq-utc-clock.hpp"
#include "main-control.hpp"
#include "rtty/rtty.hpp"
#include "ssb-demod.hpp"
#include "sstv/sstv.hpp"

#include <libft8multi/libft8multi.hpp>

#include <QCoreApplication>
#include <QCommandLineParser>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSettings>
#include <QStringList>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <csignal>
#include <limits>
#include <memory>
#include <numeric>
#include <span>
#include <string_view>
#include <vector>
#include <utility>

namespace
{
constexpr quint16 bridgePort = 50020;
constexpr quint16 piPort = 50010;
constexpr int maxPiBlock = 262144;
constexpr int zoomHalfSpanHz = 30000;
constexpr int spectrumFps = 20;
enum class RxSweepPhase { Preparing, Tuning, Measuring, RecoveringRadio, RestoringSettings, RestoringFrequency };
constexpr int rxRadioRecoveryMs = 12000;
constexpr int rxRestoreSettingsMs = 18000;
constexpr int audioFrameSamples = SsbDemodulator::audioRate / 50;
constexpr qint64 streamQueueLimit = 128 * 1024;
constexpr qint64 mainStepHz = 50;
constexpr qint64 digitalStepHz = 10;
constexpr int sstvRowsPerChunk = 2;
constexpr int sstvRowsPerBatch = 8;
constexpr qint64 sstvHighestToneHz = 2300;
constexpr auto sstvUploadTimeout = std::chrono::seconds(8);
constexpr qint64 iqPerFtSample = SsbDemodulator::inputRate / ft8multi::sample_rate;
constexpr int ftMinTxOffset = 200;
constexpr int ftMinReplyDecodeMax = ftMinTxOffset + 200; // Minimum decoder bandwidth.
constexpr int ftSignalMarginHz = 70;
constexpr int ftParallelTxUpperHz = 2900; // IC-7610 default USB TX bandwidth, TBW WIDE.
constexpr int ftParallelMaxOffset = ftParallelTxUpperHz - ftSignalMarginHz;
constexpr int ftMaxParallelQsos = 3;
#ifdef KMCONTROL_FT_PARALLEL_WRAP
constexpr int ftParallelWrapOffset = ft8multi::parallel_tx_wrap_hz;
#else
constexpr int ftParallelWrapOffset = 0;
#endif
#ifdef KMCONTROL_FT_ANSWER_MIN_0DB
constexpr bool ftAnswerMin0DbSupported = true;
#else
constexpr bool ftAnswerMin0DbSupported = false;
#endif
constexpr int maxQrzKeyBytes = 256;
constexpr auto adifCheckInterval = std::chrono::hours(1);
constexpr auto adifRetryInterval = std::chrono::minutes(1);
static_assert(SsbDemodulator::inputRate % ft8multi::sample_rate == 0);
static_assert(RxAudioFilter::sampleRate == ft8multi::sample_rate);
namespace rtty = kmcontrol::rtty;
namespace sstv = kmcontrol::sstv;
static_assert(RxAudioFilter::sampleRate == rtty::sample_rate);
static_assert(RxAudioFilter::sampleRate == sstv::sample_rate);
static_assert(sstv::height % sstvRowsPerBatch == 0);
static_assert(sstv::robot_height % sstvRowsPerBatch == 0);
static_assert(sstvRowsPerBatch % sstvRowsPerChunk == 0);
volatile std::sig_atomic_t stopRequested = 0;

void requestStop(int)
{
    stopRequested = 1;
}

using Sideband = SsbDemodulator::Sideband;
using NotchMode = RxNotch::Mode;

const QStringList notchModes{QStringLiteral("off"), QStringLiteral("manual"), QStringLiteral("auto")};

constexpr std::array sstvModes{
    std::pair{"M1", sstv::Mode::martin_m1},
    std::pair{"M2", sstv::Mode::martin_m2},
    std::pair{"S1", sstv::Mode::scottie_1},
    std::pair{"S2", sstv::Mode::scottie_2},
    std::pair{"R36", sstv::Mode::robot_36},
    std::pair{"R72", sstv::Mode::robot_72},
};

std::optional<sstv::Mode> parseSstvMode(const QString& mode)
{
    for (const auto& [code, candidate] : sstvModes)
    {
        if (mode == QLatin1String(code))
        {
            return candidate;
        }
    }
    return std::nullopt;
}

QString sstvModeName(sstv::Mode mode)
{
    for (const auto& [code, candidate] : sstvModes)
    {
        if (mode == candidate)
        {
            return QString::fromLatin1(code);
        }
    }
    return {};
}

std::optional<ft8multi::Mode> parseFtMode(const QString& mode)
{
    if (mode == QStringLiteral("FT8"))
    {
        return ft8multi::Mode::FT8;
    }
    if (mode == QStringLiteral("FT4"))
    {
        return ft8multi::Mode::FT4;
    }
    return std::nullopt;
}

struct FtDialFrequencies
{
    int standard = 0;
    int alternate = 0;

    QJsonArray toJson() const
    {
        return standard ? QJsonArray{standard, alternate} : QJsonArray{};
    }
};

FtDialFrequencies ftDialFrequencies(const Band& band, ft8multi::Mode mode)
{
    constexpr int alternateOffsetHz = 3000;
    struct Frequencies
    {
        const char* bandId;
        int ft8;
        int ft4;
        int ft8Alternate = 0;
        int ft4Alternate = 0;
    };
    static constexpr Frequencies frequencies[]{
        {"160m", 1840000, 0},
        {"80m", 3573000, 3575000},
        {"60m", 5357000, 5357000},
        {"40m", 7074000, 7047500},
        // IARU proposal FN22-C4-06 lists 10.133 MHz for FT8 and 18.097 MHz for FT4 DX.
        // On 17 m the +3 kHz FT4 fallback can put USB signals in the beacon segment.
        {"30m", 10136000, 10140000, 10133000},
        {"20m", 14074000, 14080000},
        {"17m", 18100000, 18104000, 0, 18097000},
        {"15m", 21074000, 21140000},
        {"12m", 24915000, 24919000},
        {"10m-low", 28074000, 28180000},
    };
    for (const auto& entry : frequencies)
    {
        if (band.id == QLatin1String(entry.bandId))
        {
            const bool ft4 = mode == ft8multi::Mode::FT4;
            const int standard = ft4 ? entry.ft4 : entry.ft8;
            const int alternate = ft4 ? entry.ft4Alternate : entry.ft8Alternate;
            return standard ? FtDialFrequencies{standard, alternate ? alternate : standard + alternateOffsetHz}
                            : FtDialFrequencies{};
        }
    }
    return {};
}

QString ftModeName(ft8multi::Mode mode)
{
    return mode == ft8multi::Mode::FT4 ? QStringLiteral("FT4") : QStringLiteral("FT8");
}

QString ftAutoName(ft8multi::AutoMode automatic)
{
    switch (automatic)
    {
    case ft8multi::AutoMode::CallCQ: return QStringLiteral("call-cq");
    case ft8multi::AutoMode::AnswerCQ: return QStringLiteral("answer-cq");
#ifdef KMCONTROL_FT_ANSWER_MIN_0DB
    case ft8multi::AutoMode::AnswerCQMin0Db: return QStringLiteral("answer-cq-min-0db");
#endif
    case ft8multi::AutoMode::Off: return QStringLiteral("off");
    }
    return {};
}

QString ftStateName(ft8multi::State state)
{
    switch (state)
    {
    case ft8multi::State::Receiving: return QStringLiteral("receiving");
    case ft8multi::State::CallingCQ: return QStringLiteral("calling-cq");
    case ft8multi::State::WaitingForReport: return QStringLiteral("report");
    case ft8multi::State::WaitingForRogerReport: return QStringLiteral("roger-report");
    case ft8multi::State::WaitingForAcknowledgment: return QStringLiteral("acknowledgment");
    case ft8multi::State::Closing: return QStringLiteral("closing");
    case ft8multi::State::SendingFreeText: return QStringLiteral("free-text");
    }
    return {};
}

QString ftOutcomeName(ft8multi::Outcome outcome)
{
    switch (outcome)
    {
    case ft8multi::Outcome::Completed: return QStringLiteral("completed");
    case ft8multi::Outcome::Aborted: return QStringLiteral("aborted");
    case ft8multi::Outcome::Timeout: return QStringLiteral("timeout");
    case ft8multi::Outcome::RadioError: return QStringLiteral("radio-error");
    case ft8multi::Outcome::ClockChanged: return QStringLiteral("clock-changed");
    }
    return {};
}

qint64 utcMilliseconds(ft8multi::Time utc)
{
    return std::chrono::floor<std::chrono::milliseconds>(utc.time_since_epoch()).count();
}

int ftMaxTxOffset(ft8multi::Mode mode)
{
    return mode == ft8multi::Mode::FT4 ? 3930 : 3950;
}

int ftParallelQsoLimit(ft8multi::Mode mode, int baseHz)
{
    if (ftParallelWrapOffset)
    {
        return ftMaxParallelQsos;
    }
    const int offsetLimit = 1 + std::max(0, ftParallelMaxOffset - baseHz) / ft8multi::parallel_qso_spacing(mode);
    return std::min(ftMaxParallelQsos, offsetLimit);
}

bool ftParallelReplyOffsetsSupported()
{
    // Older builds of libft8multi only support matching the RX offset for a single QSO.
    static const bool supported = [] {
        ft8multi::Config config;
        config.reply_on_rx_frequency = true;
        config.max_parallel_qsos = 2;
        try
        {
            config.validate();
            return true;
        }
        catch (const std::invalid_argument&)
        {
            return false;
        }
    }();
    return supported;
}

QString ftParallelQsoSetting(ft8multi::Mode mode)
{
    return mode == ft8multi::Mode::FT4 ? QStringLiteral("ft/ft4_max_parallel_qsos")
                                      : QStringLiteral("ft/max_parallel_qsos");
}

QString qrzKeyPath()
{
    return ftAdifPath() + QStringLiteral(".qrz-key");
}

std::optional<std::string> normalizeQrzKey(std::string_view key)
{
    const auto first = key.find_first_not_of(" \t");
    if (first == std::string_view::npos)
    {
        return std::string();
    }
    key = key.substr(first, key.find_last_not_of(" \t") - first + 1);
    if (key.size() > maxQrzKeyBytes || std::ranges::any_of(key, [](unsigned char ch) {
        return ch < 32 || ch == 127;
    }))
    {
        return std::nullopt;
    }
    return std::string(key);
}

std::string readQrzKey()
{
    const QFileInfo path(qrzKeyPath());
    if (!path.isSymLink())
    {
        if (!path.exists())
        {
            return normalizeQrzKey(qgetenv("KMCONTROL_QRZ_API_KEY").toStdString()).value_or(std::string());
        }
        QFile file(path.filePath());
        if (path.isFile() && file.open(QIODevice::ReadOnly))
        {
            auto data = file.read(maxQrzKeyBytes + 2);
            if (file.error() == QFileDevice::NoError && data.size() <= maxQrzKeyBytes + 1)
            {
                if (data.endsWith('\n'))
                {
                    data.chop(1);
                }
                if (auto key = normalizeQrzKey(data.toStdString()))
                {
                    return std::move(*key);
                }
            }
        }
    }
    qWarning("QRZ-Logbuchschlüssel konnte nicht geladen werden.");
    return {};
}

bool writeQrzKey(const std::string& key)
{
    const QFileInfo path(qrzKeyPath());
    if (path.isSymLink() || (path.exists() && !path.isFile()) || !QDir().mkpath(path.absolutePath()))
    {
        return false;
    }
    QSaveFile file(path.filePath());
    if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
    {
        return false;
    }
    // Keep explicit removal across restarts even when a legacy environment key is set.
    const QByteArray data = QByteArray::fromStdString(key) + '\n';
    return file.write(data) == data.size() && file.commit();
}

QString sidebandKey(const Band* band)
{
    return band ? QStringLiteral("audio/bandSidebands/") + band->id : QStringLiteral("audio/sideband");
}

Sideband parseSideband(const QString& mode, Sideband fallback = Sideband::Lsb)
{
    if (mode == QStringLiteral("USB"))
    {
        return Sideband::Usb;
    }
    if (mode == QStringLiteral("LSB"))
    {
        return Sideband::Lsb;
    }
    return fallback;
}

QString sidebandMode(Sideband sideband)
{
    return sideband == Sideband::Usb ? QStringLiteral("USB") : QStringLiteral("LSB");
}

QString ipv4(const QString& text)
{
    const QString input = text.trimmed();
    const QHostAddress address(input);
    if (address.protocol() != QAbstractSocket::IPv4Protocol || address.toString() != input)
    {
        return {};
    }
    return input;
}

QJsonObject describeBand(const Band& band)
{
    return {
        {QStringLiteral("id"), band.id},
        {QStringLiteral("label"), band.label},
        {QStringLiteral("low_hz"), band.lowHz},
        {QStringLiteral("high_hz"), band.highHz},
        {QStringLiteral("display_low_hz"), band.displayLowHz},
        {QStringLiteral("display_high_hz"), band.displayHighHz},
        {QStringLiteral("center_hz"), band.centerHz},
        {QStringLiteral("ft_dial_hz"), QJsonObject{
            {QStringLiteral("FT4"), ftDialFrequencies(band, ft8multi::Mode::FT4).toJson()},
            {QStringLiteral("FT8"), ftDialFrequencies(band, ft8multi::Mode::FT8).toJson()}}},
    };
}

class Backend : public QObject
{
public:
    Backend(const QString& hostOverride, int pttLeadMs)
    {
        m_rxProtectionLocked = m_settings.contains(QString::fromLatin1(MainControl::rxProtectionKey));
        m_host = m_settings.value(QStringLiteral("network/pi"), QStringLiteral("192.168.10.140")).toString();
        if (!hostOverride.isEmpty())
        {
            m_host = hostOverride;
        }
        m_radioAddress = m_settings.value(QStringLiteral("network/radio"),
                                          QString::fromLatin1(icom::radioAddress)).toString();
        m_volume = std::clamp(m_settings.value(QStringLiteral("audio/volume"), 35).toInt(), 0, 100);
        m_defaultSideband = parseSideband(m_settings.value(sidebandKey(nullptr)).toString());
        m_sideband = m_defaultSideband;
        const RxFilterSettings storedFilter{
            m_settings.value(QStringLiteral("audio/filter_low_hz"), RxFilterSettings::minimumHz).toDouble(),
            m_settings.value(QStringLiteral("audio/filter_high_hz"), RxFilterSettings::maximumHz).toDouble(),
        };
        if (storedFilter.valid() && m_demodulator.setRxFilter(storedFilter))
        {
            m_rxFilter = storedFilter;
        }
        m_nrPercent = std::clamp(m_settings.value(QStringLiteral("audio/nr_percent"), 0).toInt(), 0, 100);
        m_demodulator.setNoiseReduction(m_nrPercent);
        const auto mode = notchModes.indexOf(m_settings.value(QStringLiteral("audio/notch_mode")).toString());
        if (mode >= 0 && (mode != static_cast<int>(NotchMode::Auto) || m_demodulator.autoNotchAvailable()))
        {
            m_notchMode = static_cast<NotchMode>(mode);
        }
        m_notchHz = std::clamp(m_settings.value(QStringLiteral("audio/notch_hz"), RxNotch::defaultHz).toInt(),
                               RxNotch::minimumHz, RxNotch::maximumHz);
        m_demodulator.setNotch(m_notchMode, m_notchHz);
        m_pi.setReadBufferSize(2 * 1024 * 1024);
        m_retry.setSingleShot(true);
        m_retry.setInterval(1000);
        m_deadline.setSingleShot(true);
        m_deadline.setInterval(6000);
        connect(&m_server, &QTcpServer::newConnection, this, &Backend::acceptGui);
        connect(&m_pi, &QTcpSocket::readyRead, this, &Backend::readPi);
        connect(&m_pi, &QTcpSocket::disconnected, this, &Backend::piDisconnected);
        connect(&m_pi, &QTcpSocket::errorOccurred, this, &Backend::piError);
        connect(&m_retry, &QTimer::timeout, this, &Backend::connectPi);
        connect(&m_deadline, &QTimer::timeout, this, &Backend::piTimeout);
        const QFileInfo logbook(ftAdifPath());
        m_ftConfig.adif_log_path = logbook.absoluteFilePath().toStdString();
        if (!QDir().mkpath(logbook.absolutePath()))
        {
            qWarning("FT-Logbuch: Datenverzeichnis konnte nicht angelegt werden.");
        }
        m_ftConfig.callsign = m_settings.value(QStringLiteral("ft/callsign")).toString().toStdString();
        m_ftConfig.locator = m_settings.value(QStringLiteral("ft/locator")).toString().toStdString();
        if (!ftStationConfigured())
        {
            m_ftConfig.callsign.clear();
            m_ftConfig.locator.clear();
        }
        m_ftConfig.tx_hz = std::clamp(m_settings.value(QStringLiteral("ft/tx_hz"), 1500).toInt(),
                                     ftMinTxOffset, ftMaxTxOffset(ft8multi::Mode::FT8));
        m_ftConfig.reply_on_rx_frequency = m_settings.value(QStringLiteral("ft/reply_on_rx_frequency"), false).toBool();
        for (const auto mode : {ft8multi::Mode::FT4, ft8multi::Mode::FT8})
        {
            auto& count = mode == ft8multi::Mode::FT4 ? m_ft4ParallelQsos : m_ft8ParallelQsos;
            count = std::clamp(m_settings.value(ftParallelQsoSetting(mode), 1).toInt(),
                               1, ftParallelQsoLimit(mode, ftMinTxOffset));
        }
        m_ftLevel = std::clamp(m_settings.value(QStringLiteral("ft/tx_level"), 25).toInt(), 1, 100);
        m_mainControl->setFtTxLevel(m_ftLevel);
#ifdef KMCONTROL_FT_PARALLEL_WRAP
        m_ftConfig.parallel_max_tx_hz = ftParallelMaxOffset;
#endif
        m_ftConfig.ptt_lead_ms = pttLeadMs;
        m_ftConfig.qrz_api_key = readQrzKey();
        m_ftCleanup.setMaxThreadCount(1);
        m_adifTimer.setSingleShot(true);
        connect(&m_adifTimer, &QTimer::timeout, this, &Backend::checkAdifRetention);
        m_ftPoll.setInterval(5);
        m_ftPoll.setTimerType(Qt::PreciseTimer);
        connect(&m_ftPoll, &QTimer::timeout, this, &Backend::pollFt);
        qRegisterMetaType<ft8multi::RadioReport>();
        m_rxMeasurementTimer.setSingleShot(true);
        connect(&m_rxMeasurementTimer, &QTimer::timeout, this, &Backend::rxMeasurementTimeout);

        m_mainControl->moveToThread(&m_mainThread);
        connect(&m_mainThread, &QThread::finished, m_mainControl, &QObject::deleteLater);
        connect(m_mainControl, &MainControl::rxProtectionChanged, this, &Backend::rxProtectionChanged);
        connect(m_mainControl, &MainControl::rxMeasurementPrepared, this, &Backend::rxMeasurementPrepared);
        connect(m_mainControl, &MainControl::rxMeasurementConfigured, this, &Backend::rxMeasurementConfigured);
        connect(m_mainControl, &MainControl::rxMeasurementRestored, this, &Backend::rxMeasurementRestored);
        connect(m_mainControl, &MainControl::frequencyChanged, this, &Backend::updateMainFrequency);
        connect(m_mainControl, &MainControl::statusChanged, this, &Backend::updateMainStatus);
        connect(m_mainControl, &MainControl::sidebandChanged, this,
                [this](quint64 session, bool usb, bool data, const QString& error) {
            if (m_gui && session == m_mainSession)
            {
                send({{QStringLiteral("type"), QStringLiteral("main-sideband")},
                      {QStringLiteral("mode"), usb ? QStringLiteral("USB") : QStringLiteral("LSB")},
                      {QStringLiteral("data"), data},
                      {QStringLiteral("text"), error}});
            }
        });
        connect(m_mainControl, &MainControl::radioSettingChanged, this, &Backend::updateRadioSetting);
        connect(m_mainControl, &MainControl::rxMeterChanged, this, &Backend::updateRxMeter);
        connect(m_mainControl, &MainControl::txMetersChanged, this, &Backend::updateTxMeters);
        connect(m_mainControl, &MainControl::txChanged, this, &Backend::updateTx);
        connect(m_mainControl, &MainControl::digitalTxReported, this, &Backend::reportFtRadio);
        connect(m_mainControl, &MainControl::streamTxChanged, this, &Backend::reportStreamTx);
        connect(m_mainControl, &MainControl::sstvTxProgress, this, &Backend::reportSstvTxProgress);
        m_mainThread.start();
    }

    ~Backend() override
    {
        m_mainControl->cancelPtt();
        cancelStreamTx();
        stopFt();
        if (m_gui)
        {
            disconnect(m_gui, nullptr, this, nullptr);
            m_gui->abort();
        }
        // Save band-specific RX settings before closing the Pi stream and changing SUB.
        QMetaObject::invokeMethod(m_mainControl, "stop", Qt::BlockingQueuedConnection);
        disconnect(&m_pi, nullptr, this, nullptr);
        m_pi.abort();
        m_spectrumThread.quit();
        m_spectrumThread.wait();
        m_mainThread.quit();
        m_mainThread.wait();
        m_ftCleanup.waitForDone();
    }

    bool start()
    {
        auto spectrum = std::make_unique<Spectrum>();
        if (!spectrum->ready())
        {
            qCritical("FFT konnte nicht initialisiert werden.");
            return false;
        }
        if (!m_demodulator.ready())
        {
            qCritical("LiquidDSP konnte nicht initialisiert werden.");
            return false;
        }
        if (!m_server.listen(QHostAddress::LocalHost, bridgePort))
        {
            qCritical().noquote() << m_server.errorString();
            return false;
        }
        m_spectrum = spectrum.release();
        m_spectrum->moveToThread(&m_spectrumThread);
        connect(&m_spectrumThread, &QThread::finished, m_spectrum, &QObject::deleteLater);
        m_spectrumThread.setObjectName(QStringLiteral("kmcontrol-fft"));
        m_spectrumThread.start();
        checkAdifRetention();
        qInfo("Web-Bridge-Schnittstelle auf 127.0.0.1:50020");
        if (!m_ftConfig.qrz_api_key.empty())
        {
            qInfo("Automatischer QRZ-Logbuch-Upload aktiv.");
        }
        return true;
    }

private:
    void send(const QJsonObject& object)
    {
        if (!m_gui)
        {
            return;
        }
        QByteArray message = QJsonDocument(object).toJson(QJsonDocument::Compact);
        message.append('\n');
        m_gui->write(message);
    }

    void state(const QString& phase, const QString& text, const Band* band = nullptr)
    {
        QJsonObject message{
            {QStringLiteral("type"), QStringLiteral("state")},
            {QStringLiteral("phase"), phase},
            {QStringLiteral("text"), text},
        };
        if (band)
        {
            message.insert(QStringLiteral("band"), band->id);
        }
        send(message);
    }

    void acceptGui()
    {
        while (m_server.hasPendingConnections())
        {
            QTcpSocket* client = m_server.nextPendingConnection();
            if (m_gui || m_rxMeasurementId || m_rxProtectionPending)
            {
                client->write("{\"type\":\"state\",\"phase\":\"error\",\"text\":\"Backend bereits belegt.\"}\n");
                connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
                client->disconnectFromHost();
                continue;
            }
            m_gui = client;
            m_gui->setReadBufferSize(8192);
            connect(m_gui, &QTcpSocket::readyRead, this, &Backend::readGui);
            connect(m_gui, &QTcpSocket::disconnected, this, &Backend::guiDisconnected);
            QJsonArray catalog;
            for (const Band& band : bands())
            {
                catalog.append(describeBand(band));
            }
            send({{QStringLiteral("type"), QStringLiteral("bands")},
                  {QStringLiteral("version"), 1},
                  {QStringLiteral("zoom_half_span_hz"), zoomHalfSpanHz},
                  {QStringLiteral("bands"), catalog}});
            state(QStringLiteral("idle"), QStringLiteral("Band auswählen"));
            sendSetup();
            sendRxFilter();
            sendFtState();
            sendRttyState();
            sendSstvState();
            startMainControl();
            sendRxProtection(0, -1, {});
        }
    }

    void readGui()
    {
        while (m_gui && m_gui->canReadLine())
        {
            const auto request = QJsonDocument::fromJson(m_gui->readLine(4096)).object();
            const QString operation = request.value(QStringLiteral("op")).toString();
            if (operation == QStringLiteral("ptt") || operation == QStringLiteral("tx_audio"))
            {
                handleTxInput(request, operation == QStringLiteral("ptt"));
                continue;
            }
            if (operation == QStringLiteral("rx_measurement"))
            {
                handleRxMeasurement(request);
                continue;
            }
            if (operation.startsWith(QStringLiteral("ft_")))
            {
                handleFtCommand(operation, request);
                continue;
            }
            if (operation.startsWith(QStringLiteral("rtty_tx_")))
            {
                handleRttyTx(operation, request);
                continue;
            }
            if (operation == QStringLiteral("rtty_rx"))
            {
                selectRtty(request);
                continue;
            }
            if (operation == QStringLiteral("sstv_mode"))
            {
                selectSstv(request.value(QStringLiteral("mode")).toString());
                continue;
            }
            if (operation.startsWith(QStringLiteral("sstv_tx_")))
            {
                handleSstvTx(operation, request);
                continue;
            }
            if (operation == QStringLiteral("rtty_step") || operation == QStringLiteral("sstv_step"))
            {
                const bool receiving = operation == QStringLiteral("sstv_step")
                    ? m_sstvDemodulating : m_rttyDemodulating;
                if (receiving && !m_clientPttId && !streamTxBusy())
                {
                    stepMain(request.value(QStringLiteral("steps")).toInt(), digitalStepHz);
                }
                continue;
            }
            if ((rxGuideLocked() || m_rxMeasurementId) && operation == QStringLiteral("setup"))
            {
                setupReply(request, false, QStringLiteral("Adresse kann während der RX-Messung nicht geändert werden."));
                continue;
            }
            if ((m_rxPaused || m_clientPttId || streamTxBusy()) &&
                (operation == QStringLiteral("band") || operation == QStringLiteral("set_main") ||
                 operation == QStringLiteral("step_main") || operation == QStringLiteral("setup")))
            {
                if (operation == QStringLiteral("setup"))
                {
                    setupReply(request, false, QStringLiteral("Adresse kann während TX nicht geändert werden."));
                }
                continue;
            }
            if (operation == QStringLiteral("set_main"))
            {
                requestMain(request);
                continue;
            }
            if (operation == QStringLiteral("step_main"))
            {
                stepMain(request.value(QStringLiteral("steps")).toInt());
                continue;
            }
            if (operation == QStringLiteral("get_setup"))
            {
                sendSetup();
                continue;
            }
            if (operation == QStringLiteral("setup"))
            {
                applySetup(request);
                continue;
            }
            if (operation == QStringLiteral("sideband"))
            {
                const auto band = request.value(QStringLiteral("band"));
                if (!streamTxBusy() && (band.isUndefined() || (m_desired && band.toString() == m_desired->id)))
                {
                    selectSideband(request.value(QStringLiteral("mode")).toString());
                }
                continue;
            }
            if (operation == QStringLiteral("rx_filter"))
            {
                setRxFilter(request);
                continue;
            }
            if (operation == QStringLiteral("volume"))
            {
                setVolume(request.value(QStringLiteral("percent")).toInt(-1));
                continue;
            }
            if (operation == QStringLiteral("rf_power") || operation == QStringLiteral("compressor") ||
                operation == QStringLiteral("preamp"))
            {
                requestRadioSetting(operation, request);
                continue;
            }
            if (operation == QStringLiteral("audio_output"))
            {
                setAudioOutput(request.value(QStringLiteral("output")).toString());
                continue;
            }
            const QString id = request.value(QStringLiteral("id")).toString();
            const Band* band = nullptr;
            for (const Band& item : bands())
            {
                if (item.id == id)
                {
                    band = &item;
                    break;
                }
            }
            if (operation != QStringLiteral("band") || !band)
            {
                state(QStringLiteral("error"), QStringLiteral("Unbekannter Bandbefehl"));
                continue;
            }
            const bool newBand = m_desired != band;
            if (m_rxMeasurementId)
            {
                continue;
            }
            if (m_desired && newBand)
            {
                QMetaObject::invokeMethod(m_mainControl, "bandChanged", Qt::QueuedConnection, Q_ARG(quint64, m_mainSession));
            }
            m_desired = band;
            m_sideband = parseSideband(m_settings.value(sidebandKey(band)).toString(), m_defaultSideband);
            setRadioMode();
            send({{QStringLiteral("type"), QStringLiteral("sideband")},
                  {QStringLiteral("band"), band->id},
                  {QStringLiteral("mode"), sidebandMode(m_sideband)}});
            if (newBand)
            {
                stopFt();
                tuneMainToBand(*band);
            }
            if (m_pi.state() == QAbstractSocket::UnconnectedState)
            {
                connectPi();
            }
            else if (m_header && !m_pending)
            {
                tune();
            }
        }
        if (m_gui && m_gui->bytesAvailable() >= 4096)
        {
            m_gui->abort();
        }
    }

    void sendSetup()
    {
        send({{QStringLiteral("type"), QStringLiteral("setup")},
              {QStringLiteral("radio_ip"), m_radioAddress},
              {QStringLiteral("pi_ip"), m_host},
              {QStringLiteral("mode"), sidebandMode(m_sideband)},
              {QStringLiteral("volume"), m_volume},
              {QStringLiteral("qrz_configured"), !m_ftConfig.qrz_api_key.empty()}});
    }

    void setupReply(const QJsonObject& request, bool ok, const QString& text = {})
    {
        send({{QStringLiteral("type"), QStringLiteral("setup-result")},
              {QStringLiteral("request_id"), request.value(QStringLiteral("request_id"))},
              {QStringLiteral("ok"), ok},
              {QStringLiteral("text"), text}});
    }

    void applySetup(const QJsonObject& request)
    {
        const auto radioValue = request.value(QStringLiteral("radio_ip"));
        const auto piValue = request.value(QStringLiteral("pi_ip"));
        const bool hasRadio = !radioValue.isUndefined();
        const bool hasPi = !piValue.isUndefined();
        const QString radio = hasRadio ? ipv4(radioValue.toString()) : m_radioAddress;
        const QString pi = hasPi ? ipv4(piValue.toString()) : m_host;
        if ((!hasRadio && !hasPi) || (hasRadio && radio.isEmpty()) || (hasPi && pi.isEmpty()))
        {
            setupReply(request, false, QStringLiteral("Eine gültige IPv4-Adresse eingeben."));
            return;
        }

        if (hasRadio)
        {
            m_settings.setValue(QStringLiteral("network/radio"), radio);
        }
        if (hasPi)
        {
            m_settings.setValue(QStringLiteral("network/pi"), pi);
        }

        if (m_radioAddress != radio)
        {
            stopFt();
            m_radioAddress = radio;
            setMainFrequency(0, false);
            sendMainStatus(QStringLiteral("MAIN: LAN-CI-V verbinden …"));
            startMainControl();
            if (m_desired)
            {
                tuneMainToBand(*m_desired);
            }
        }
        if (m_host != pi)
        {
            stopFt();
            m_host = pi;
            m_pi.abort();
            m_deadline.stop();
            resetPi();
            connectPi();
        }
        m_settings.sync();
        sendSetup();
        const bool saved = m_settings.status() == QSettings::NoError;
        const QString result = saved ? QString() : QStringLiteral("Adresse aktiv. Dauerhaftes Speichern fehlgeschlagen.");
        setupReply(request, saved, result);
    }

    void configureQrzKey(const QJsonObject& request)
    {
        const auto input = request.value(QStringLiteral("key"));
        auto key = input.isString() ? normalizeQrzKey(input.toString().toStdString()) : std::nullopt;
        if (!key)
        {
            setupReply(request, false, QStringLiteral("Ungültiger QRZ-Logbuchschlüssel."));
            return;
        }
        if (!writeQrzKey(*key))
        {
            setupReply(request, false, QStringLiteral("QRZ-Logbuchschlüssel konnte nicht gespeichert werden."));
            return;
        }
        if (*key != m_ftConfig.qrz_api_key)
        {
            stopFt();
            m_ftConfig.qrz_api_key = std::move(*key);
            startFt();
            sendFtState();
        }
        sendSetup();
        setupReply(request, true);
    }

    void selectSideband(const QString& mode)
    {
        if (mode != QStringLiteral("USB") && mode != QStringLiteral("LSB"))
        {
            return;
        }
        const auto sideband = parseSideband(mode);
        if (!m_desired)
        {
            m_defaultSideband = sideband;
        }
        m_settings.setValue(sidebandKey(m_desired), mode);
        m_settings.sync();
        if (m_settings.status() != QSettings::NoError)
        {
            qWarning("Seitenband konnte nicht gespeichert werden.");
        }
        if (m_sideband != sideband)
        {
            m_sideband = sideband;
            if (!m_ftMode)
            {
                updateDemodulator();
            }
        }
        setRadioMode();
    }

    void setRadioMode()
    {
        using ReceiveMode = MainControl::ReceiveMode;
        auto mode = ReceiveMode::Voice;
        if (m_ftMode)
        {
            mode = ReceiveMode::Ft;
        }
        else if (m_rtty || m_sstv)
        {
            mode = ReceiveMode::Data;
        }
        const auto sideband = m_sideband == Sideband::Usb ? icom::Sideband::Usb : icom::Sideband::Lsb;
        QMetaObject::invokeMethod(m_mainControl, [control = m_mainControl, session = m_mainSession, sideband, mode] {
            control->setReceiveMode(session, sideband, mode);
        }, Qt::QueuedConnection);
    }

    int detectedNotchHz() const
    {
        return m_demodulating ? m_demodulator.detectedNotchHz() : 0;
    }

    static QJsonValue notchFrequencyValue(int frequency)
    {
        return frequency ? QJsonValue(frequency) : QJsonValue();
    }

    void publishNotchFrequency()
    {
        const int frequency = detectedNotchHz();
        if (frequency != m_reportedNotchHz)
        {
            m_reportedNotchHz = frequency;
            send({{QStringLiteral("type"), QStringLiteral("notch-frequency")},
                  {QStringLiteral("hz"), notchFrequencyValue(frequency)}});
        }
    }

    void sendRxFilter(const QJsonValue& requestId = {}, const QString& text = {})
    {
        send({{QStringLiteral("type"), QStringLiteral("rx-filter")},
              {QStringLiteral("low_hz"), m_rxFilter.lowHz},
              {QStringLiteral("high_hz"), m_rxFilter.highHz},
              {QStringLiteral("nr_percent"), m_ftMode ? 0 : m_nrPercent},
              {QStringLiteral("notch_mode"), notchModes.at(static_cast<int>(m_ftMode ? NotchMode::Off : m_notchMode))},
              {QStringLiteral("notch_hz"), m_notchHz},
              {QStringLiteral("notch_detected_hz"), notchFrequencyValue(detectedNotchHz())},
              {QStringLiteral("ft_bypass"), m_ftMode.has_value()},
              {QStringLiteral("request_id"), requestId},
              {QStringLiteral("text"), text}});
    }

    void setRxFilter(const QJsonObject& request)
    {
        const RxFilterSettings settings{
            request.value(QStringLiteral("low_hz")).toDouble(-1),
            request.value(QStringLiteral("high_hz")).toDouble(-1),
        };
        // A delayed slider update from the FT view must not store the bypass values.
        const bool effectsEditable = !m_ftMode && !request.value(QStringLiteral("ft_bypass")).toBool();
        const int percent = effectsEditable ? request.value(QStringLiteral("nr_percent")).toInt(-1) : m_nrPercent;
        const auto requestId = request.value(QStringLiteral("request_id"));
        if (!settings.valid() || percent < 0 || percent > 100)
        {
            sendRxFilter(requestId, QStringLiteral("Filtergrenzen 100–4000 Hz, mindestens 500 Hz Abstand. NR 0–100 %."));
            return;
        }
        const auto mode = effectsEditable && request.contains(QStringLiteral("notch_mode"))
            ? notchModes.indexOf(request.value(QStringLiteral("notch_mode")).toString())
            : static_cast<int>(m_notchMode);
        const int notchHz = effectsEditable && request.contains(QStringLiteral("notch_hz"))
            ? request.value(QStringLiteral("notch_hz")).toInt(-1) : m_notchHz;
        if (mode < 0 || notchHz < RxNotch::minimumHz || notchHz > RxNotch::maximumHz)
        {
            sendRxFilter(requestId, QStringLiteral("Ungültiger Notch-Modus oder Frequenz außerhalb 100–4000 Hz."));
            return;
        }
        if (mode == static_cast<int>(NotchMode::Auto) && !m_demodulator.autoNotchAvailable())
        {
            sendRxFilter(requestId, QStringLiteral("Auto-Notch ist derzeit nicht verfügbar."));
            return;
        }
        if (!m_demodulator.setRxFilter(settings))
        {
            sendRxFilter(requestId, QStringLiteral("Der RX-Filter konnte nicht eingestellt werden."));
            return;
        }
        if (mode != static_cast<int>(m_notchMode) || notchHz != m_notchHz)
        {
            m_notchMode = static_cast<NotchMode>(mode);
            m_notchHz = notchHz;
            m_demodulator.setNotch(m_notchMode, notchHz);
            m_settings.setValue(QStringLiteral("audio/notch_mode"), notchModes.at(mode));
            m_settings.setValue(QStringLiteral("audio/notch_hz"), notchHz);
        }
        if (settings != m_rxFilter || percent != m_nrPercent)
        {
            m_rxFilter = settings;
            m_nrPercent = percent;
            m_demodulator.setNoiseReduction(m_ftMode ? 0 : percent);
            m_settings.setValue(QStringLiteral("audio/filter_low_hz"), settings.lowHz);
            m_settings.setValue(QStringLiteral("audio/filter_high_hz"), settings.highHz);
            m_settings.setValue(QStringLiteral("audio/nr_percent"), percent);
            updateDemodulator(false);
        }
        sendRxFilter(requestId);
        publishNotchFrequency();
    }

    void setVolume(int percent)
    {
        if (percent < 0 || percent > 100)
        {
            return;
        }
        m_volume = percent;
        m_settings.setValue(QStringLiteral("audio/volume"), m_volume);
    }

    void setAudioOutput(const QString& output)
    {
        if (output != QStringLiteral("browser") && output != QStringLiteral("off"))
        {
            return;
        }
        const bool enabled = output == QStringLiteral("browser");
        if (enabled != m_streamAudio)
        {
            m_streamAudio = enabled;
            updateDemodulator(false);
        }
    }

    bool ftStationConfigured() const
    {
        return !m_ftConfig.callsign.empty() && !m_ftConfig.locator.empty();
    }

    bool ftCanTransmit() const
    {
        return m_ft && ftStationConfigured() && m_ftDemodulating && m_mainConfirmed &&
            m_txReady && !m_rxPaused && !rxGuideLocked() && !m_rxMeasurementId && !m_clientPttId && !streamTxBusy() &&
            !m_ftRadio && m_active && m_active == m_desired && m_active->id != QStringLiteral("cb") &&
            m_mainHz >= m_active->lowHz &&
            (m_ftConfig.reply_on_rx_frequency ? ftMinTxOffset : ftPrimaryTxOffset()) <= ftMaxTxOffsetForBand(*m_ftMode);
    }

    int ftTxOffset() const
    {
        return m_ftMode ? std::min(m_ftConfig.tx_hz, ftMaxTxOffset(*m_ftMode)) : m_ftConfig.tx_hz;
    }

    int ftPrimaryTxOffset() const
    {
        const int base = ftTxOffset();
        return ftParallelWrapOffset && base > ftParallelMaxOffset && ftParallelQsos(*m_ftMode) > 1
            ? ftParallelWrapOffset : base;
    }

    int ftParallelQsos(ft8multi::Mode mode) const
    {
        if (m_ftConfig.reply_on_rx_frequency && !ftParallelReplyOffsetsSupported())
        {
            return 1;
        }
        const int saved = mode == ft8multi::Mode::FT4 ? m_ft4ParallelQsos : m_ft8ParallelQsos;
        return std::min(saved, ftParallelQsoLimit(mode, ftTxOffset()));
    }

    int ftMaxTxOffsetForBand(ft8multi::Mode mode) const
    {
        const auto bandLimit = m_active->highHz - m_mainHz - ftSignalMarginHz;
        const int maxOffset = ftParallelQsos(mode) > 1 ? ftParallelMaxOffset : ftMaxTxOffset(mode);
        return static_cast<int>(std::clamp<qint64>(bandLimit, 0, maxOffset));
    }

    void sendFtState()
    {
        const auto mode = m_ftMode.value_or(ft8multi::Mode::FT8);
        const auto now = ft8multi::Time::clock::now();
        const bool sending = m_ftRadio && m_ftRadio->started;
        const bool armed = m_ftArmed && m_ftTxAuthorized;
        const auto* timing = m_ftTxTiming && armed && !sending && (!m_ftRadio || !m_ftRadio->cancelled)
            ? &*m_ftTxTiming : nullptr;
        QJsonArray activeQsos;
        for (const auto& qso : m_ftActiveQsos)
        {
            activeQsos.append(QJsonObject{{QStringLiteral("peer"), QString::fromStdString(qso.peer)},
                                          {QStringLiteral("state"), ftStateName(qso.state)},
                                          {QStringLiteral("tx_hz"), qso.tx_hz},
                                          {QStringLiteral("retries"), static_cast<int>(qso.retries)}});
        }
        QJsonArray txOffsets;
#ifdef KMCONTROL_FT_PARALLEL_WRAP
        if (!m_ftConfig.reply_on_rx_frequency)
        {
            for (const int offset : ft8multi::parallel_tx_offsets(mode, ftTxOffset(), ftParallelQsos(mode), ftParallelMaxOffset))
            {
                txOffsets.append(offset);
            }
        }
#endif
        m_ftStateSent = std::chrono::steady_clock::now();
        send({{QStringLiteral("type"), QStringLiteral("ft-state")},
              {QStringLiteral("mode"), m_ftMode ? ftModeName(*m_ftMode) : QStringLiteral("off")},
              {QStringLiteral("available"), true},
              {QStringLiteral("configured"), ftStationConfigured()},
              {QStringLiteral("ready"), bool(m_ft)},
              {QStringLiteral("tx_ready"), ftCanTransmit()},
              {QStringLiteral("armed"), armed},
              {QStringLiteral("sending"), sending},
              {QStringLiteral("busy"), m_ftState != ft8multi::State::Receiving || !m_ftActiveQsos.empty() || m_ftRadio.has_value()},
              {QStringLiteral("state"), ftStateName(m_ftState)},
              {QStringLiteral("auto"), ftAutoName(m_ftAuto)},
              {QStringLiteral("answer_cq_min_0db"), ftAnswerMin0DbSupported},
              {QStringLiteral("peer"), m_ftPeer},
              {QStringLiteral("retries"), static_cast<int>(m_ftRetries)},
              {QStringLiteral("callsign"), QString::fromStdString(m_ftConfig.callsign)},
              {QStringLiteral("locator"), QString::fromStdString(m_ftConfig.locator)},
              {QStringLiteral("tx_hz"), ftTxOffset()},
              {QStringLiteral("tx_level"), m_ftLevel},
              {QStringLiteral("reply_on_rx_frequency"), m_ftConfig.reply_on_rx_frequency},
              {QStringLiteral("reply_on_rx_frequency_parallel"), ftParallelReplyOffsetsSupported()},
              {QStringLiteral("max_parallel_qsos"), ftParallelQsos(mode)},
              {QStringLiteral("parallel_qso_spacing_hz"), ft8multi::parallel_qso_spacing(mode)},
              {QStringLiteral("parallel_max_offset_hz"), ftParallelMaxOffset},
              {QStringLiteral("tx_offsets_hz"), txOffsets},
              {QStringLiteral("active_qsos"), activeQsos},
              {QStringLiteral("receive_revision"), static_cast<qint64>(m_ftReceiveRevision)},
              {QStringLiteral("utc_ms"), utcMilliseconds(now)},
              {QStringLiteral("next_tx_ms"), timing ? QJsonValue(utcMilliseconds(timing->audio_start)) : QJsonValue()},
              {QStringLiteral("next_tx_planned"), timing && timing->planned},
              {QStringLiteral("slot_ms"), m_ftMode ? static_cast<int>(ft8multi::slot_duration(*m_ftMode).count()) : 0}});
    }

    void setVoiceEffectsForFt()
    {
        m_demodulator.setNoiseReduction(m_ftMode ? 0 : m_nrPercent);
        m_demodulator.setNotch(m_ftMode ? NotchMode::Off : m_notchMode, m_notchHz);
    }

    void ftReply(const QJsonObject& request, bool ok, const QString& text = {})
    {
        send({{QStringLiteral("type"), QStringLiteral("ft-reply")},
              {QStringLiteral("request_id"), request.value(QStringLiteral("request_id"))},
              {QStringLiteral("ok"), ok},
              {QStringLiteral("text"), text}});
    }

    void selectFtMode(const QJsonObject& request)
    {
        const auto name = request.value(QStringLiteral("mode")).toString();
        const auto mode = parseFtMode(name);
        if (!mode && name != QStringLiteral("off"))
        {
            ftReply(request, false, QStringLiteral("Unbekannte FT-Betriebsart."));
            return;
        }
        if (mode != m_ftMode)
        {
            if (mode && (m_rxPaused || m_clientPttId || m_ftRadio || streamTxBusy()))
            {
                ftReply(request, false, QStringLiteral("Betriebsart kann während TX nicht geändert werden."));
                return;
            }
            if (mode && m_rtty)
            {
                m_rtty.reset();
                sendRttyState();
            }
            if (mode && m_sstv)
            {
                setSstvMode(QStringLiteral("off"));
            }
            setFtMode(mode);
            setRadioMode();
        }
        sendFtState();
        ftReply(request, true);
    }

    void selectFtFrequency(const QJsonObject& request)
    {
        if (!m_ftMode || !m_desired || request.value(QStringLiteral("band")).toString() != m_desired->id ||
            request.value(QStringLiteral("mode")).toString() != ftModeName(*m_ftMode))
        {
            ftReply(request, false, QStringLiteral("FT-Band oder Betriebsart wurde geändert."));
            return;
        }

        const auto frequencies = ftDialFrequencies(*m_desired, *m_ftMode);
        const int hz = request.value(QStringLiteral("hz")).toInt(-1);
        if (!frequencies.standard || (hz != frequencies.standard && hz != frequencies.alternate))
        {
            ftReply(request, false, QStringLiteral("Ungültige FT-Frequenz für dieses Band."));
            return;
        }
        if (m_rxPaused || m_clientPttId || m_ftRadio || streamTxBusy())
        {
            ftReply(request, false, QStringLiteral("Frequenz kann während TX nicht geändert werden."));
            return;
        }
        if (hz != m_mainHz || !m_mainConfirmed)
        {
            tuneMain(hz, hz);
        }
        ftReply(request, true);
    }

    void setFtMode(std::optional<ft8multi::Mode> mode)
    {
        stopFt();
        const bool bypassChanged = m_ftMode.has_value() != mode.has_value();
        m_ftMode = mode;
        if (bypassChanged)
        {
            setVoiceEffectsForFt();
            sendRxFilter();
        }
        if (mode)
        {
            m_ftPoll.start();
            if (m_desired)
            {
                const auto frequency = ftDialFrequencies(*m_desired, *mode).standard;
                if (frequency && (frequency != m_mainHz || !m_mainConfirmed))
                {
                    tuneMain(frequency, frequency);
                }
            }
        }
        else
        {
            m_ftPoll.stop();
        }
        updateDemodulator(bypassChanged);
        startFt();
    }

    void sendRttyState()
    {
        send({{QStringLiteral("type"), QStringLiteral("rtty-state")},
              {QStringLiteral("enabled"), bool(m_rtty)},
              {QStringLiteral("tx_supported"), true},
              {QStringLiteral("reverse"), m_rttyReverse},
              {QStringLiteral("mark_hz"), static_cast<int>(rtty::mark_hz)},
              {QStringLiteral("space_hz"), static_cast<int>(rtty::space_hz)}});
    }

    void selectRtty(const QJsonObject& request)
    {
        const auto enabled = request.value(QStringLiteral("enabled"));
        const auto reverse = request.value(QStringLiteral("reverse"));
        if (!enabled.isBool() || !reverse.isBool())
        {
            return;
        }
        if (streamTxBusy() || (enabled.toBool() && (m_rxPaused || m_clientPttId || m_ftRadio)))
        {
            sendRttyState();
            return;
        }
        if (enabled.toBool() && m_sstv)
        {
            setSstvMode(QStringLiteral("off"));
        }
        if (enabled.toBool() && m_ftMode)
        {
            setFtMode(std::nullopt);
            sendFtState();
        }
        const bool wasEnabled = bool(m_rtty);
        if (!enabled.toBool())
        {
            m_rtty.reset();
        }
        else if (!m_rtty || m_rttyReverse != reverse.toBool())
        {
            m_rttyReverse = reverse.toBool();
            m_rtty = std::make_unique<rtty::Decoder>([this](char c) { m_rttyText.append(c); }, m_rttyReverse);
            send({{QStringLiteral("type"), QStringLiteral("rtty-reset")}});
        }
        if (wasEnabled != bool(m_rtty))
        {
            setRadioMode();
            updateDemodulator(bool(m_rtty));
        }
        sendRttyState();
    }

    void resetRtty()
    {
        if (m_rtty)
        {
            m_rtty->reset();
            send({{QStringLiteral("type"), QStringLiteral("rtty-reset")}});
        }
    }

    void rttyTxReply(const QJsonObject& request, bool ok, const QString& text = {})
    {
        send({{QStringLiteral("type"), QStringLiteral("rtty-tx-reply")},
              {QStringLiteral("id"), request.value(QStringLiteral("id"))},
              {QStringLiteral("request_id"), request.value(QStringLiteral("request_id"))},
              {QStringLiteral("ok"), ok}, {QStringLiteral("text"), text}});
    }

    bool streamTxBusy() const { return m_rttyTxId || m_sstvTxId; }

    bool canStreamTx(qint64 dialHz, qint64 highestToneHz) const
    {
        if (m_ftMode || m_ftRadio || m_clientPttId || streamTxBusy() || rxGuideLocked() || m_rxMeasurementId ||
            !m_txReady || m_rxPaused || !m_mainConfirmed || dialHz != m_mainHz ||
            !m_active || m_active != m_desired || m_active->id == QStringLiteral("cb"))
        {
            return false;
        }
        const qint64 toneEdge = dialHz + (m_sideband == Sideband::Usb ? highestToneHz : -highestToneHz);
        return std::min(dialHz, toneEdge) >= m_active->lowHz &&
               std::max(dialHz, toneEdge) <= m_active->highHz;
    }

    void handleRttyTx(const QString& operation, const QJsonObject& request)
    {
        const auto value = request.value(QStringLiteral("id")).toDouble();
        if (value < 1 || value > std::numeric_limits<quint32>::max() || std::floor(value) != value)
        {
            return;
        }
        const auto id = static_cast<quint32>(value);
        const bool start = operation == QStringLiteral("rtty_tx_start");
        const bool write = operation == QStringLiteral("rtty_tx_write");
        if (operation == QStringLiteral("rtty_tx_stop") || operation == QStringLiteral("rtty_tx_keepalive"))
        {
            if (id == m_rttyTxId)
            {
                m_mainControl->controlStreamTx(m_mainSession, id, operation == QStringLiteral("rtty_tx_stop"));
            }
            return;
        }
        if (!start && !write)
        {
            return;
        }

        const auto input = request.value(QStringLiteral("text"));
        const auto finish = request.value(QStringLiteral("finish"));
        if ((write && (!input.isString() || !finish.isBool())) || (start && !input.isUndefined() && !input.isString()))
        {
            rttyTxReply(request, false, QStringLiteral("Ungültiger RTTY-Text."));
            return;
        }
        const auto text = input.toString().toStdString();
        if (text.size() > rtty::tx_text_bytes)
        {
            rttyTxReply(request, false, QStringLiteral("RTTY-Text ist zu lang."));
            return;
        }
        try
        {
            std::optional<std::string> accepted;
            if (start)
            {
                const auto level = request.value(QStringLiteral("level")).toInt(-1);
                const auto dial = request.value(QStringLiteral("dial_hz")).toDouble();
                if (level < 1 || level > 100 || dial != m_mainHz ||
                    !m_rttyDemodulating || !canStreamTx(m_mainHz, rtty::mark_hz))
                {
                    rttyTxReply(request, false, QStringLiteral("RTTY-TX nicht bereit."));
                    return;
                }
                auto encoder = std::make_unique<rtty::Encoder>(level, m_rttyReverse);
                accepted = encoder->enqueue(text);
                if (!input.isUndefined())
                {
                    if (accepted && accepted->find_first_not_of(" \n") == std::string::npos)
                    {
                        rttyTxReply(request, false, QStringLiteral("RTTY-Text ist leer."));
                        return;
                    }
                    encoder->finish();
                }
                if (accepted)
                {
                    const auto sideband = m_sideband == Sideband::Usb ? icom::Sideband::Usb : icom::Sideband::Lsb;
                    if (!m_mainControl->openStreamTx(m_mainSession, id, m_mainHz, sideband, std::move(encoder)))
                    {
                        rttyTxReply(request, false, QStringLiteral("RTTY-TX nicht bereit."));
                        return;
                    }
                    m_rttyTxId = id;
                }
            }
            else if (id == m_rttyTxId)
            {
                accepted = m_mainControl->writeRttyTx(m_mainSession, id, text, finish.toBool());
            }
            if (!accepted)
            {
                rttyTxReply(request, false, QStringLiteral("RTTY-Sendepuffer voll oder Sendung beendet."));
                return;
            }
            rttyTxReply(request, true, QString::fromStdString(*accepted));
        }
        catch (const std::invalid_argument&)
        {
            rttyTxReply(request, false, QStringLiteral("Der Text enthält ein Zeichen, das ITA2 nicht unterstützt."));
        }
    }

    void reportStreamTx(quint64 session, quint32 id, bool isSstv, bool sending, const QString& error)
    {
        auto& currentId = isSstv ? m_sstvTxId : m_rttyTxId;
        if (session != m_mainSession || id != currentId)
        {
            return;
        }
        if (!sending)
        {
            currentId = 0;
        }
        const auto type = isSstv ? QStringLiteral("sstv-tx-state") : QStringLiteral("rtty-tx-state");
        send({{QStringLiteral("type"), type},
              {QStringLiteral("id"), static_cast<double>(id)}, {QStringLiteral("sending"), sending},
              {QStringLiteral("text"), error}});
    }

    void reportSstvTxProgress(quint64 session, quint32 id, unsigned row)
    {
        if (session == m_mainSession && id == m_sstvTxId)
        {
            send({{QStringLiteral("type"), QStringLiteral("sstv-tx-progress")},
                  {QStringLiteral("id"), static_cast<double>(id)},
                  {QStringLiteral("row"), static_cast<int>(row)}});
        }
    }

    void cancelStreamTx()
    {
        if (const auto id = m_sstvTxId ? m_sstvTxId : m_rttyTxId)
        {
            m_mainControl->controlStreamTx(m_mainSession, id, true);
        }
        m_sstvUpload.reset();
    }

    void sendSstvState()
    {
        send({{QStringLiteral("type"), QStringLiteral("sstv-state")},
              {QStringLiteral("mode"), m_sstvMode},
              {QStringLiteral("receiving"), m_sstvDemodulating}});
    }

    void selectSstv(const QString& mode)
    {
        const bool enabled = mode == QStringLiteral("auto") || parseSstvMode(mode).has_value();
        if ((!enabled && mode != QStringLiteral("off")) || streamTxBusy() ||
            (enabled && (m_rxPaused || m_clientPttId || m_ftRadio)))
        {
            sendSstvState();
            return;
        }
        if (enabled && m_ftMode)
        {
            setFtMode(std::nullopt);
            sendFtState();
        }
        if (enabled && m_rtty)
        {
            m_rtty.reset();
            sendRttyState();
        }
        setSstvMode(mode);
        setRadioMode();
    }

    void setSstvMode(const QString& mode)
    {
        if (mode == m_sstvMode)
        {
            sendSstvState();
            return;
        }
        m_sstvUpload.reset();
        if (m_sstv)
        {
            m_sstv->reset();
        }
        m_sstvMode = mode;
        if (mode == QStringLiteral("off"))
        {
            m_sstv.reset();
        }
        else
        {
            m_sstv = std::make_unique<sstv::Decoder>(sstv::Decoder::Callbacks{
                [this](sstv::Frame frame) {
                    send({{QStringLiteral("type"), QStringLiteral("sstv-begin")},
                          {QStringLiteral("mode"), sstvModeName(frame.mode)},
                          {QStringLiteral("partial"), frame.partial}});
                },
                [this](const sstv::Line& line) {
                    const QByteArray rgb(reinterpret_cast<const char*>(line.rgb.data()), line.rgb.size());
                    send({{QStringLiteral("type"), QStringLiteral("sstv-line")},
                          {QStringLiteral("row"), static_cast<int>(line.index)},
                          {QStringLiteral("rgb"), QString::fromLatin1(rgb.toBase64())},
                          {QStringLiteral("locked"), line.synchronized},
                          {QStringLiteral("offset_hz"), qRound(line.frequency_offset_hz)}});
                },
                [this](bool complete) {
                    send({{QStringLiteral("type"), QStringLiteral("sstv-end")},
                          {QStringLiteral("complete"), complete}});
                },
            }, parseSstvMode(mode));
        }
        // The retiring decoder was already closed above, and a new one starts clean.
        m_sstvDemodulating = false;
        updateDemodulator();
        if (!m_sstvDemodulating)
        {
            sendSstvState();
        }
    }

    struct SstvUpload
    {
        quint32 id;
        qint64 dialHz;
        Sideband sideband;
        sstv::Mode mode;
        int level;
        std::chrono::steady_clock::time_point deadline;
        int nextRow = 0;
        sstv::Image image{};
    };

    void handleSstvTx(const QString& operation, const QJsonObject& request)
    {
        const double value = request.value(QStringLiteral("id")).toDouble();
        if (!std::isfinite(value) || value < 1 || value > std::numeric_limits<quint32>::max() ||
            std::floor(value) != value)
        {
            return;
        }
        const auto id = static_cast<quint32>(value);
        const auto progress = [this, value](int row) {
            send({{QStringLiteral("type"), QStringLiteral("sstv-tx-upload")},
                  {QStringLiteral("id"), value}, {QStringLiteral("next_row"), row}});
        };
        const auto fail = [this, id, value](const QString& error) {
            if (m_sstvUpload && m_sstvUpload->id == id)
            {
                m_sstvUpload.reset();
            }
            send({{QStringLiteral("type"), QStringLiteral("sstv-tx-state")},
                  {QStringLiteral("id"), value}, {QStringLiteral("sending"), false},
                  {QStringLiteral("text"), error}});
        };

        if (operation == QStringLiteral("sstv_tx_stop") || operation == QStringLiteral("sstv_tx_keepalive"))
        {
            const bool stop = operation == QStringLiteral("sstv_tx_stop");
            if (id == m_sstvTxId)
            {
                m_mainControl->controlStreamTx(m_mainSession, id, stop);
            }
            else if (stop && m_sstvUpload && id == m_sstvUpload->id)
            {
                m_sstvUpload.reset();
            }
            return;
        }

        if (m_sstvTxId)
        {
            return;
        }
        if (operation == QStringLiteral("sstv_tx_prepare"))
        {
            const auto selection = request.value(QStringLiteral("mode"));
            const auto mode = selection.isUndefined()
                ? std::optional{parseSstvMode(m_sstvMode).value_or(sstv::Mode::martin_m1)}
                : parseSstvMode(selection.toString());
            if (!mode)
            {
                fail(QStringLiteral("Unbekannte SSTV-Sendebetriebsart."));
                return;
            }
            const int level = request.value(QStringLiteral("level")).toInt();
            const auto dial = request.value(QStringLiteral("dial_hz")).toDouble();
            if (level < 1 || level > 100 || dial != m_mainHz ||
                !m_sstvDemodulating || !canStreamTx(m_mainHz, sstvHighestToneHz))
            {
                fail(QStringLiteral("SSTV-TX nicht bereit."));
                return;
            }
            m_sstvUpload = std::make_unique<SstvUpload>(id, m_mainHz, m_sideband, *mode, level,
                                                       std::chrono::steady_clock::now() + sstvUploadTimeout);
            progress(0);
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (!m_sstvUpload || id != m_sstvUpload->id || now >= m_sstvUpload->deadline)
        {
            fail(QStringLiteral("SSTV-Bildübertragung unterbrochen."));
            return;
        }
        auto& upload = *m_sstvUpload;
        const auto rows = static_cast<int>(sstv::image_height(upload.mode));
        if (operation == QStringLiteral("sstv_tx_chunk"))
        {
            const int row = request.value(QStringLiteral("row")).toInt(-1);
            const auto rgb = QByteArray::fromBase64(request.value(QStringLiteral("rgb")).toString().toLatin1(),
                                                    QByteArray::AbortOnBase64DecodingErrors);
            constexpr auto lineBytes = static_cast<int>(sstv::RgbLine{}.size());
            if (row != upload.nextRow || row + sstvRowsPerChunk > rows ||
                rgb.size() != sstvRowsPerChunk * lineBytes)
            {
                fail(QStringLiteral("Ungültige SSTV-Bilddaten."));
                return;
            }
            for (int i = 0; i < sstvRowsPerChunk; ++i)
            {
                std::copy_n(rgb.constData() + i * lineBytes, lineBytes, upload.image[row + i].begin());
            }
            upload.nextRow += sstvRowsPerChunk;
            upload.deadline = now + sstvUploadTimeout;
            if (upload.nextRow % sstvRowsPerBatch == 0)
            {
                progress(upload.nextRow);
            }
            return;
        }
        if (operation != QStringLiteral("sstv_tx_start"))
        {
            return;
        }
        if (upload.nextRow != rows)
        {
            fail(QStringLiteral("Ungültige SSTV-Bilddaten."));
            return;
        }
        if (!m_sstvDemodulating || upload.sideband != m_sideband || !canStreamTx(upload.dialHz, sstvHighestToneHz))
        {
            fail(QStringLiteral("SSTV-TX nicht bereit."));
            return;
        }
        const auto sideband = m_sideband == Sideband::Usb ? icom::Sideband::Usb : icom::Sideband::Lsb;
        auto encoder = std::make_unique<sstv::Encoder>(upload.mode, upload.image, upload.level, icom::txAudioRate);
        if (!m_mainControl->openStreamTx(m_mainSession, id, upload.dialHz, sideband, std::move(encoder)))
        {
            fail(QStringLiteral("SSTV-TX nicht bereit."));
            return;
        }
        m_sstvTxId = id;
        m_sstvUpload.reset();
    }

    bool saveFtStation(const ft8multi::Config& config, int level, std::optional<int> parallelQsos)
    {
        QSettings::SettingsMap fields{
            {QStringLiteral("ft/callsign"), QString::fromStdString(config.callsign)},
            {QStringLiteral("ft/locator"), QString::fromStdString(config.locator)},
            {QStringLiteral("ft/tx_hz"), config.tx_hz},
            {QStringLiteral("ft/tx_level"), level},
            {QStringLiteral("ft/reply_on_rx_frequency"), config.reply_on_rx_frequency},
        };
        if (parallelQsos)
        {
            fields.insert(ftParallelQsoSetting(config.mode), *parallelQsos);
        }
        QSettings settings;
        QSettings::SettingsMap previous;
        for (auto field = fields.cbegin(); field != fields.cend(); ++field)
        {
            previous.insert(field.key(), settings.value(field.key()));
            settings.setValue(field.key(), field.value());
        }
        settings.sync();
        if (settings.status() == QSettings::NoError)
        {
            return true;
        }
        for (auto field = previous.cbegin(); field != previous.cend(); ++field)
        {
            if (field.value().isValid())
            {
                settings.setValue(field.key(), field.value());
            }
            else
            {
                settings.remove(field.key());
            }
        }
        return false;
    }

    void configureFt(const QJsonObject& request)
    {
        auto config = m_ftConfig;
        config.callsign = request.value(QStringLiteral("callsign")).toString().trimmed().toUpper().toStdString();
        config.locator = request.value(QStringLiteral("locator")).toString().trimmed().toUpper().toStdString();
        config.mode = m_ftMode.value_or(ft8multi::Mode::FT8);
        auto& savedParallelQsos = config.mode == ft8multi::Mode::FT4 ? m_ft4ParallelQsos : m_ft8ParallelQsos;
        config.tx_hz = request.value(QStringLiteral("tx_hz")).toInt(-1);
        const auto replyOnRx = request.value(QStringLiteral("reply_on_rx_frequency"));
        const auto parallelQsos = request.value(QStringLiteral("max_parallel_qsos"));
        const bool saveParallelQsos = !parallelQsos.isUndefined();
        const int level = request.value(QStringLiteral("tx_level")).toInt(-1);
        const int limit = ftParallelQsoLimit(config.mode, config.tx_hz);
        const int parallelCount = saveParallelQsos ? parallelQsos.toInt(-1) : std::min(savedParallelQsos, limit);
        if (config.callsign.empty() || config.locator.empty())
        {
            ftReply(request, false, QStringLiteral("Für FT-TX Rufzeichen und QTH-Locator eingeben."));
            return;
        }
        try
        {
            if (config.tx_hz < ftMinTxOffset || config.tx_hz > ftMaxTxOffset(config.mode) || level < 1 || level > 100)
            {
                throw std::invalid_argument("Ungültiger TX-Offset oder TX-Pegel.");
            }
            if (!replyOnRx.isUndefined())
            {
                if (!replyOnRx.isBool())
                {
                    throw std::invalid_argument("Ungültige Einstellung für die Antwort auf RX-Offset.");
                }
                config.reply_on_rx_frequency = replyOnRx.toBool();
            }
            if (parallelCount > ftMaxParallelQsos)
            {
                throw std::invalid_argument("Maximal drei parallele QSOs sind erlaubt.");
            }
            if (parallelCount < 1 || parallelCount > limit)
            {
                throw std::invalid_argument("QSO-Anzahl oder TX-Offset für Parallelbetrieb verringern.");
            }
            config.max_parallel_qsos = config.reply_on_rx_frequency && !ftParallelReplyOffsetsSupported() ? 1 : parallelCount;
            config.validate();
            if (config.callsign != m_ftConfig.callsign)
            {
                const auto cq = ft8multi::encode(config.mode, "CQ " + config.callsign + " " + config.locator.substr(0, 4),
                                                 config.tx_hz, config.callsign);
                if (cq.message.kind != ft8multi::Kind::CQ || cq.message.source != config.callsign)
                {
                    throw std::invalid_argument("Rufzeichen kann nicht in einem CQ übertragen werden.");
                }
            }
        }
        catch (const std::exception& error)
        {
            ftReply(request, false, QString::fromUtf8(error.what()));
            return;
        }
        if (!saveFtStation(config, level, saveParallelQsos ? std::optional(parallelCount) : std::nullopt))
        {
            ftReply(request, false, QStringLiteral("FT-Einstellungen konnten nicht gespeichert werden."));
            return;
        }
        const bool stationChanged = config.callsign != m_ftConfig.callsign ||
            config.locator != m_ftConfig.locator || config.tx_hz != ftTxOffset();
        const bool replyOptionChanged = config.reply_on_rx_frequency != m_ftConfig.reply_on_rx_frequency;
        const bool parallelChanged = config.max_parallel_qsos != ftParallelQsos(config.mode);
        if (m_ft && (stationChanged || replyOptionChanged || parallelChanged))
        {
            stopFt(replyOptionChanged && !stationChanged);
        }
        if (saveParallelQsos)
        {
            savedParallelQsos = parallelCount;
        }
        m_ftConfig = std::move(config);
        m_ftLevel = level;
        m_mainControl->setFtTxLevel(m_ftLevel);
        startFt();
        sendFtState();
        ftReply(request, true);
    }

    void handleFtCommand(const QString& operation, const QJsonObject& request)
    {
        m_ftLastCommand = std::chrono::steady_clock::now();
        m_adifResumeAuto = ft8multi::AutoMode::Off;
        if (operation == QStringLiteral("ft_qrz_key"))
        {
            configureQrzKey(request);
            return;
        }
        if (operation == QStringLiteral("ft_mode"))
        {
            selectFtMode(request);
            return;
        }
        if (operation == QStringLiteral("ft_frequency"))
        {
            selectFtFrequency(request);
            return;
        }
        if (operation == QStringLiteral("ft_config"))
        {
            configureFt(request);
            return;
        }
        using Type = ft8multi::Command::Type;
        const auto submit = [&](bool queued) {
            ftReply(request, queued, queued ? QString() : QStringLiteral("libft8multi hat den Befehl nicht angenommen."));
        };
        if (operation == QStringLiteral("ft_abort"))
        {
            submit(!m_ft || disarmFt());
            sendFtState();
            return;
        }
        const auto automatic = operation == QStringLiteral("ft_auto")
            ? request.value(QStringLiteral("auto")).toString() : QString();
        const bool disableAuto = automatic == QStringLiteral("off");
        if (disableAuto && !m_ft)
        {
            submit(true);
            return;
        }
        if (!disableAuto)
        {
            if (!m_ftMode || !ftStationConfigured())
            {
                ftReply(request, false, QStringLiteral("Für FT-TX Rufzeichen und QTH-Locator eingeben."));
                return;
            }
            if (!m_ft)
            {
                ftReply(request, false, QStringLiteral("FT-Empfang ist nicht bereit."));
                return;
            }
            maybeArmFt();
            if (!m_ftTxAuthorized || !ftCanTransmit())
            {
                ftReply(request, false, QStringLiteral("TX ist belegt oder MAIN ist nicht sendebereit."));
                return;
            }
            const bool usesFixedOffset = automatic == QStringLiteral("call-cq") ||
                operation == QStringLiteral("ft_cq") || operation == QStringLiteral("ft_free_text") ||
                (operation == QStringLiteral("ft_start_qso") && request.value(QStringLiteral("decode_id")).toString().isEmpty());
            if (usesFixedOffset && ftPrimaryTxOffset() > ftMaxTxOffsetForBand(*m_ftMode))
            {
                ftReply(request, false, QStringLiteral("Der eingestellte Audiooffset liegt außerhalb des TX-Bereichs."));
                return;
            }
        }
        if (operation == QStringLiteral("ft_auto"))
        {
            ft8multi::Command command(Type::SetAuto);
            if (automatic == QStringLiteral("call-cq"))
            {
                command.automatic = ft8multi::AutoMode::CallCQ;
            }
            else if (automatic == QStringLiteral("answer-cq") ||
                     (ftAnswerMin0DbSupported && automatic == QStringLiteral("answer-cq-min-0db")))
            {
                if (m_ftConfig.reply_on_rx_frequency && ftMaxTxOffsetForBand(*m_ftMode) < ftMinReplyDecodeMax)
                {
                    ftReply(request, false, QStringLiteral("Der TX-Bereich ist für automatische Antworten auf RX-Offset zu schmal."));
                    return;
                }
                command.automatic = ft8multi::AutoMode::AnswerCQ;
#ifdef KMCONTROL_FT_ANSWER_MIN_0DB
                if (automatic == QStringLiteral("answer-cq-min-0db"))
                {
                    command.automatic = ft8multi::AutoMode::AnswerCQMin0Db;
                }
#endif
            }
            else if (!disableAuto)
            {
                ftReply(request, false, QStringLiteral("Ungültiger FT-Befehl."));
                return;
            }
            command.request_id = ++m_ftNextRequest;
            if (m_ft->command(command))
            {
                m_ftAutoRequests.insert(command.request_id, request);
            }
            else
            {
                submit(false);
            }
            return;
        }
        if (operation == QStringLiteral("ft_free_text"))
        {
            submit(m_ft->send_free_text(request.value(QStringLiteral("text")).toString().toStdString()));
            return;
        }

        const bool startQso = operation == QStringLiteral("ft_start_qso");
        if (!startQso && operation != QStringLiteral("ft_cq"))
        {
            ftReply(request, false, QStringLiteral("Ungültiger FT-Befehl."));
            return;
        }
        ft8multi::Command command(startQso ? Type::StartQso : Type::CallCQ);
        const auto requestedParity = request.value(QStringLiteral("parity"));
        if (!requestedParity.isUndefined())
        {
            const int parity = requestedParity.toInt(-1);
            if (parity != 0 && parity != 1)
            {
                ftReply(request, false, QStringLiteral("Ungültige Slotparität."));
                return;
            }
            command.tx_parity = parity;
        }
        if (startQso)
        {
            command.peer = request.value(QStringLiteral("peer")).toString().trimmed().toUpper().toStdString();
            const auto id = request.value(QStringLiteral("decode_id")).toString();
            if (!id.isEmpty())
            {
                const auto decodeId = id.toULongLong();
                // Match the exact decimal form emitted in ft-decode.
                const auto selected = QString::number(decodeId) == id
                    ? std::ranges::find_if(m_ftDecodes, [&](const auto& row) { return row.first == decodeId; })
                    : m_ftDecodes.end();
                if (selected == m_ftDecodes.end() || selected->second.message.source != command.peer)
                {
                    ftReply(request, false, QStringLiteral("Decode ist veraltet oder passt nicht zum Rufzeichen."));
                    return;
                }
                const auto offset = std::round(selected->second.frequency_hz);
                if (m_ftConfig.reply_on_rx_frequency &&
                    (!std::isfinite(offset) || offset < ftMinTxOffset || offset > ftMaxTxOffsetForBand(*m_ftMode)))
                {
                    ftReply(request, false, QStringLiteral("Der Empfangsoffset liegt außerhalb des TX-Bereichs."));
                    return;
                }
                command.selected = selected->second;
            }
        }
        submit(m_ft->command(std::move(command)));
    }

    void reportAdifRetentionError(const QString& error)
    {
        const auto text = QStringLiteral("ADIF-Aufbewahrung: %1").arg(error);
        qWarning().noquote() << text;
        sendFtNotice(QStringLiteral("adif"), text, {}, QStringLiteral("error"));
    }

    void checkAdifRetention()
    {
        if (m_ft)
        {
            const bool waitingForContact = m_ftState == ft8multi::State::Receiving ||
                (m_ftAuto == ft8multi::AutoMode::CallCQ && m_ftState == ft8multi::State::CallingCQ && m_ftPeer.isEmpty());
            if (!waitingForContact || !m_ftActiveQsos.empty() || m_ftRadio ||
                std::chrono::steady_clock::now() - m_ftLastCommand < std::chrono::seconds(1))
            {
                m_adifTimer.start(adifRetryInterval);
                return;
            }
        }

        const auto now = QDateTime::currentDateTimeUtc();
        const auto path = QString::fromStdString(m_ftConfig.adif_log_path.string());
        try
        {
            const auto checked = kmcontrol::retainAdif(path, now, false);
            if (checked != kmcontrol::AdifRetention::Expired)
            {
                m_adifTimer.start(checked == kmcontrol::AdifRetention::Busy ? adifRetryInterval : adifCheckInterval);
                return;
            }
        }
        catch (const std::exception& error)
        {
            reportAdifRetentionError(QString::fromUtf8(error.what()));
            m_adifTimer.start(adifCheckInterval);
            return;
        }

        // libft8multi opens the log before locking its inode. Drain every writer
        // before replacing that inode so a late append cannot go to the old file.
        const auto automatic = m_ftAuto;
        stopFt();
        m_adifMaintenance = true;
        m_adifResumeAuto = automatic;
        m_ftCleanup.start([this, path, now] {
            auto result = kmcontrol::AdifRetention::Unchanged;
            QString error;
            try
            {
                result = kmcontrol::retainAdif(path, now, true);
            }
            catch (const std::exception& failure)
            {
                error = QString::fromUtf8(failure.what());
            }
            QMetaObject::invokeMethod(this, [this, result, error] {
                m_adifMaintenance = false;
                const auto automatic = std::exchange(m_adifResumeAuto, ft8multi::AutoMode::Off);
                if (!error.isEmpty())
                {
                    reportAdifRetentionError(error);
                }
                m_adifTimer.start(result == kmcontrol::AdifRetention::Busy ? adifRetryInterval : adifCheckInterval);
                startFt();
                if (automatic != ft8multi::AutoMode::Off && m_ft && ftCanTransmit())
                {
                    maybeArmFt();
                    if (m_ftTxAuthorized)
                    {
                        ft8multi::Command command(ft8multi::Command::Type::SetAuto);
                        command.automatic = automatic;
                        m_ft->command(std::move(command));
                    }
                }
                sendFtState();
            }, Qt::QueuedConnection);
        });
    }

    void startFt()
    {
        if (m_adifMaintenance || m_ft || !m_ftMode || m_mainHz <= 0 || !m_active || m_active != m_desired)
        {
            return;
        }
        try
        {
            auto config = m_ftConfig;
            config.mode = *m_ftMode;
            config.tx_hz = ftTxOffset();
            config.max_parallel_qsos = ftParallelQsos(config.mode);
            config.dial_frequency_hz = m_mainHz;
            if (config.reply_on_rx_frequency)
            {
                config.decode.max_hz = std::clamp(ftMaxTxOffsetForBand(config.mode), ftMinReplyDecodeMax, config.decode.max_hz);
            }
            m_ft = std::make_unique<ft8multi::Transceiver>(std::move(config));
        }
        catch (const std::exception& error)
        {
            sendFtNotice(QStringLiteral("error"), QString::fromUtf8(error.what()));
        }
    }

    void stopFt(bool preserveDecodes = false)
    {
        m_adifResumeAuto = ft8multi::AutoMode::Off;
        m_ftTxAuthorized = false;
        m_ftDisarmRequest = 0;
        cancelFtRadio();
        if (m_ft)
        {
            if (!preserveDecodes)
            {
                ++m_ftReceiveRevision;
            }
            m_ft->stop();
            for (const auto& action : m_ft->take_radio_actions())
            {
                if (action.type == ft8multi::RadioAction::Type::Cancel)
                {
                    cancelFtRadio();
                }
            }
            for (const auto& event : m_ft->take_events())
            {
                if (event.type >= ft8multi::Event::Type::LogSaved && event.type <= ft8multi::Event::Type::QrzError)
                {
                    handleFtEvent(event);
                }
            }
            // Destruction can wait for an outstanding QRZ upload.
            m_ftCleanup.start([radio = std::shared_ptr<ft8multi::Transceiver>(std::move(m_ft))]() mutable {
                radio.reset();
            });
        }
        if (!preserveDecodes)
        {
            m_ftDecodes.clear();
        }
        m_ftAudioRejectionLogged = false;
        m_ftArmed = false;
        m_ftAuto = ft8multi::AutoMode::Off;
        m_ftState = ft8multi::State::Receiving;
        m_ftTxTiming.reset();
        m_ftPeer.clear();
        m_ftRetries = 0;
        m_ftActiveQsos.clear();
        for (const auto& request : std::as_const(m_ftAutoRequests))
        {
            ftReply(request, false, QStringLiteral("FT-Automatik wurde zurückgesetzt."));
        }
        m_ftAutoRequests.clear();
    }

    bool disarmFt()
    {
        m_ftTxAuthorized = m_ftArmed = false;
        m_ftAuto = ft8multi::AutoMode::Off;
        m_ftTxTiming.reset();
        cancelFtRadio();
        ft8multi::Command command(ft8multi::Command::Type::DisarmTx);
        // Wait for the scheduler to cancel its old TX actions before rearming.
        command.request_id = m_ftDisarmRequest = ++m_ftNextRequest;
        return m_ft->command(command);
    }

    void maybeArmFt()
    {
        if (!m_ftTxAuthorized && !m_ftArmed && !m_ftDisarmRequest && ftCanTransmit())
        {
            m_ftTxAuthorized = m_ft->command(ft8multi::Command(ft8multi::Command::Type::ArmTx));
        }
    }

    void cancelFtRadio()
    {
        if (m_ftRadio && !m_ftRadio->cancelled)
        {
            m_ftRadio->cancelled = true;
            m_mainControl->cancelDigitalTx(m_ftRadio->token);
        }
    }

    void handleFtRadio(const ft8multi::RadioAction& action)
    {
        using Type = ft8multi::RadioAction::Type;
        const auto& playback = action.tx;
        if (action.type == Type::Cancel)
        {
            if (m_ftRadio && m_ftRadio->id == playback.id)
            {
                cancelFtRadio();
            }
            return;
        }
        if (!m_ftTxAuthorized || !m_ftArmed)
        {
            return;
        }
        if (!ftCanTransmit() || playback.mode != *m_ftMode || playback.streams.empty() ||
            std::ranges::any_of(playback.streams, [&](const ft8multi::TxStream& stream) {
                return !std::isfinite(stream.frequency_hz) || stream.frequency_hz < ftMinTxOffset ||
                    stream.frequency_hz > ftMaxTxOffsetForBand(playback.mode);
            }))
        {
            m_ft->report_radio({playback.id, ft8multi::RadioReport::Status::Failed, {}, "MAIN ist nicht sendebereit."});
            return;
        }
        const auto token = ++m_ftNextTxToken;
        m_ftRadio = FtRadio{token, playback.id};
        QMetaObject::invokeMethod(m_mainControl, [control = m_mainControl, session = m_mainSession,
                                  token, hz = m_mainHz, playback] {
            control->scheduleDigitalTx(session, token, hz, playback);
        }, Qt::QueuedConnection);
        sendFtState();
    }

    void reportFtRadio(quint64 session, quint64 token, const ft8multi::RadioReport& report)
    {
        if (session != m_mainSession || !m_ftRadio || m_ftRadio->token != token || m_ftRadio->id != report.id)
        {
            return;
        }
        if (m_ft && !m_ftRadio->cancelled)
        {
            if (!m_ft->report_radio(report))
            {
                disarmFt();
            }
            else if (report.status == ft8multi::RadioReport::Status::Failed)
            {
                m_ftTxAuthorized = false;
            }
        }
        if (report.status == ft8multi::RadioReport::Status::Started)
        {
            m_ftRadio->started = !m_ftRadio->cancelled;
        }
        else
        {
            m_ftRadio.reset();
        }
        sendFtState();
    }

    void sendFtNotice(const QString& kind, const QString& text, const QString& peer = {},
                      const QString& outcome = {})
    {
        send({{QStringLiteral("type"), QStringLiteral("ft-notice")},
              {QStringLiteral("kind"), kind}, {QStringLiteral("text"), text},
              {QStringLiteral("peer"), peer}, {QStringLiteral("outcome"), outcome}});
    }

    void handleFtEvent(const ft8multi::Event& event)
    {
        using Type = ft8multi::Event::Type;
        switch (event.type)
        {
        case Type::Rx:
        case Type::Tx:
        {
            const auto& message = event.rx ? event.rx->message : *event.tx;
            const auto utc = utcMilliseconds(event.utc);
            QJsonObject row{{QStringLiteral("type"), event.type == Type::Rx ? QStringLiteral("ft-decode") : QStringLiteral("ft-tx")},
                            {QStringLiteral("mode"), ftModeName(event.mode)},
                            {QStringLiteral("slot_utc_ms"), utc},
                            {QStringLiteral("audio_hz"), event.frequency_hz},
                            {QStringLiteral("dial_hz"), m_mainHz},
                            {QStringLiteral("text"), QString::fromStdString(message.text)},
                            {QStringLiteral("source"), QString::fromStdString(message.source)},
                            {QStringLiteral("destination"), QString::fromStdString(message.destination)},
                            {QStringLiteral("value"), QString::fromStdString(message.value)},
                            {QStringLiteral("cq"), message.kind == ft8multi::Kind::CQ}};
            if (event.rx)
            {
                const auto id = ++m_ftNextDecodeId;
                m_ftDecodes.emplace_back(id, *event.rx);
                if (m_ftDecodes.size() > 512)
                {
                    m_ftDecodes.pop_front();
                }
                row.insert(QStringLiteral("decode_id"), QString::number(id));
                row.insert(QStringLiteral("snr_db"), event.rx->snr_db);
                row.insert(QStringLiteral("dt_s"), event.rx->dt_seconds);
                if (event.rx->worked_recently.has_value())
                {
                    row.insert(QStringLiteral("worked_recently"), *event.rx->worked_recently);
                }
            }
            else if (event.audio_start)
            {
                row.insert(QStringLiteral("audio_start_ms"), utcMilliseconds(*event.audio_start));
            }
            send(row);
            break;
        }
        case Type::StateChanged:
            m_ftState = event.state;
            if (m_ftArmed && !event.armed)
            {
                m_ftTxAuthorized = false;
            }
            m_ftArmed = event.armed && m_ftTxAuthorized;
            m_ftAuto = m_ftTxAuthorized ? event.automatic : ft8multi::AutoMode::Off;
            m_ftPeer = QString::fromStdString(event.peer);
            m_ftRetries = event.retries;
            m_ftActiveQsos = event.active_qsos;
            sendFtState();
            break;
        case Type::Finished:
        case Type::FreeTextFinished:
            sendFtNotice(event.type == Type::Finished ? QStringLiteral("qso") : QStringLiteral("free-text"),
                         QString::fromStdString(event.detail), QString::fromStdString(event.peer),
                         event.outcome ? ftOutcomeName(*event.outcome) : QString());
            break;
        case Type::LogSaved:
        case Type::LogError:
        case Type::QrzUploaded:
        case Type::QrzError:
        {
            const bool qrz = event.type == Type::QrzUploaded || event.type == Type::QrzError;
            const bool ok = event.type == Type::LogSaved || event.type == Type::QrzUploaded;
            sendFtNotice(qrz ? QStringLiteral("qrz") : QStringLiteral("adif"), QString::fromStdString(event.detail),
                         QString::fromStdString(event.peer), ok ? QStringLiteral("completed") : QStringLiteral("error"));
            if (!ok)
            {
                qWarning("FT-Logbuch: %s", event.detail.c_str());
            }
            break;
        }
        case Type::CommandRejected:
        case Type::CommandApplied:
        {
            if (m_ftDisarmRequest && m_ftDisarmRequest == event.request_id)
            {
                m_ftDisarmRequest = 0;
            }
            const bool ok = event.type == Type::CommandApplied;
            const auto request = m_ftAutoRequests.take(event.request_id);
            const auto detail = QString::fromStdString(event.detail);
            if (!request.isEmpty())
            {
                ftReply(request, ok, detail);
            }
            else if (!ok)
            {
                sendFtNotice(QStringLiteral("error"), detail);
            }
            break;
        }
        case Type::ReceiveReset:
            break;
        case Type::SlotMissed:
        case Type::Radio:
            if (event.type == Type::Radio)
            {
                qWarning("FT-Funkgerät: %s", event.detail.c_str());
            }
            sendFtNotice(event.type == Type::SlotMissed ? QStringLiteral("slot") : QStringLiteral("error"),
                         QString::fromStdString(event.detail));
            break;
        }
    }

    void pollFt()
    {
        const auto lastStateSent = m_ftStateSent;
        bool timingChanged = false;
        if (m_ft)
        {
            if (m_ftTxAuthorized && !m_ftRadio && !ftCanTransmit())
            {
                disarmFt();
            }
            auto [events, timing] = m_ft->take_events_with_timing();
            timingChanged = m_ftTxTiming != timing;
            m_ftTxTiming = timing;
            for (const auto& event : events)
            {
                handleFtEvent(event);
            }
            for (const auto& action : m_ft->take_radio_actions())
            {
                handleFtRadio(action);
            }
            maybeArmFt();
        }
        if ((timingChanged && m_ftStateSent == lastStateSent) ||
            std::chrono::steady_clock::now() - m_ftStateSent >= std::chrono::seconds(1))
        {
            sendFtState();
        }
    }

    void startMainControl()
    {
        m_mainControl->cancelPtt();
        cancelStreamTx();
        m_rttyTxId = m_sstvTxId = 0;
        cancelFtRadio();
        m_ftRadio.reset();
        m_clientPttId = 0;
        m_txReady = false;
        m_rxConfirmed = false;
        ++m_mainSession;
        m_mainRevision = 0;
        for (int index = 0; index < MainControl::RadioSettingCount; ++index)
        {
            updateRadioSetting(m_mainSession, index, -1, {});
        }
        QMetaObject::invokeMethod(m_mainControl, "start", Qt::QueuedConnection,
                                  Q_ARG(QString, m_radioAddress),
                                  Q_ARG(quint64, m_mainSession));
        if (m_desired || m_ftMode || m_rtty || m_sstv)
        {
            setRadioMode();
        }
    }

    void handleTxInput(const QJsonObject& request, bool control)
    {
        const auto value = request.value(QStringLiteral("id")).toDouble(0);
        if (!std::isfinite(value) || value < 1 || value > std::numeric_limits<quint32>::max() ||
            std::floor(value) != value)
        {
            return;
        }
        const auto id = static_cast<quint32>(value);
        if (control)
        {
            const auto action = request.value(QStringLiteral("action")).toString();
            bool latched = false;
            if (action == QStringLiteral("start"))
            {
                const auto mode = request.value(QStringLiteral("mode")).toString(QStringLiteral("hold"));
                if (!m_txReady || m_rxPaused || rxGuideLocked() || m_rxMeasurementId || m_clientPttId || m_ftMode || m_rtty || m_sstv ||
                    m_ftRadio || streamTxBusy())
                {
                    return;
                }
                if (mode != QStringLiteral("hold") && mode != QStringLiteral("toggle"))
                {
                    return;
                }
                latched = mode == QStringLiteral("toggle");
                if (m_ftTxAuthorized)
                {
                    disarmFt();
                }
                m_clientPttId = id;
            }
            else if (id != m_clientPttId ||
                     (action != QStringLiteral("stop") && action != QStringLiteral("keepalive")))
            {
                return;
            }
            else if (action == QStringLiteral("stop"))
            {
                m_clientPttId = 0;
            }
            m_mainControl->pttInput(m_mainSession, id, action, latched);
        }
        else if (id == m_clientPttId)
        {
            auto pcm = QByteArray::fromBase64(request.value(QStringLiteral("pcm")).toString().toLatin1(),
                                              QByteArray::AbortOnBase64DecodingErrors);
            if (pcm.size() == icom::txAudioBytes)
            {
                m_mainControl->txAudioInput(m_mainSession, id, std::move(pcm));
            }
        }
    }

    void requestRadioSetting(const QString& operation, const QJsonObject& request)
    {
        if (m_rxPaused || m_clientPttId || streamTxBusy() ||
            (rxGuideLocked() && operation == QStringLiteral("preamp")) ||
            (rxGuideLocked() && operation == QStringLiteral("rf_power")))
        {
            return;
        }

        int index;
        int value;
        if (operation == QStringLiteral("rf_power"))
        {
            const int percent = request.value(QStringLiteral("percent")).toInt(-1);
            if (percent < 0 || percent > 100)
            {
                return;
            }
            index = MainControl::RfPower;
            value = (percent * icom::maxRfPowerLevel + 50) / 100;
        }
        else
        {
            index = operation == QStringLiteral("compressor") ? MainControl::Compressor : MainControl::Preamp;
            value = request.value(QStringLiteral("value")).toInt(-1);
        }
        QMetaObject::invokeMethod(m_mainControl, "setRadioSetting", Qt::QueuedConnection,
                                  Q_ARG(quint64, m_mainSession), Q_ARG(int, index), Q_ARG(int, value));
    }

    void updateRadioSetting(quint64 session, int index, int value, const QString& text)
    {
        if (session != m_mainSession)
        {
            return;
        }

        if (index == MainControl::RfPower)
        {
            const QJsonValue percent = value < 0 ? QJsonValue(QJsonValue::Null)
                : QJsonValue((value * 100 + icom::maxRfPowerLevel / 2) / icom::maxRfPowerLevel);
            send({{QStringLiteral("type"), QStringLiteral("rf-power")},
                  {QStringLiteral("percent"), percent},
                  {QStringLiteral("text"), text}});
            return;
        }
        const QString type = index == MainControl::Compressor ? QStringLiteral("compressor") : QStringLiteral("preamp");
        send({{QStringLiteral("type"), type},
              {QStringLiteral("value"), value < 0 ? QJsonValue(QJsonValue::Null) : QJsonValue(value)},
              {QStringLiteral("text"), text}});
    }

    void updateRxMeter(quint64 session, int level)
    {
        if (m_gui && session == m_mainSession)
        {
            send({{QStringLiteral("type"), QStringLiteral("rx-meter")},
                  {QStringLiteral("level"), level < 0 ? QJsonValue() : QJsonValue(level)}});
        }
    }

    void updateTxMeters(quint64 session, int power, int swr)
    {
        if (m_gui && session == m_mainSession)
        {
            send({{QStringLiteral("type"), QStringLiteral("tx-meters")},
                  {QStringLiteral("po"), power < 0 ? QJsonValue() : QJsonValue(power)},
                  {QStringLiteral("swr"), swr < 0 ? QJsonValue() : QJsonValue(swr)}});
        }
    }

    void updateTx(quint64 session, const QString& phase, bool ready, const QString& text, const QString& cause)
    {
        if (!m_gui || session != m_mainSession)
        {
            return;
        }
        m_rxConfirmed = phase == QStringLiteral("rx");
        m_txReady = ready && m_rxConfirmed;
        if (m_rxMeasurementId)
        {
            updateRxMeasurementRadio(phase, cause);
        }
        if (m_ft && m_ftTxAuthorized && !m_txReady && !m_ftRadio)
        {
            disarmFt();
        }
        if (phase == QStringLiteral("rx") || phase == QStringLiteral("offline") ||
            phase == QStringLiteral("unknown") || !ready)
        {
            m_mainControl->cancelPtt();
            m_clientPttId = 0;
        }
        const bool paused = phase != QStringLiteral("rx") && phase != QStringLiteral("offline");
        const bool changed = paused != m_rxPaused;
        m_rxPaused = paused;
        send({{QStringLiteral("type"), QStringLiteral("tx")},
              {QStringLiteral("phase"), phase},
              {QStringLiteral("ready"), ready},
              {QStringLiteral("text"), text}});
        if (changed)
        {
            resetSpectrum();
            updateDemodulator();
            if (paused)
            {
                m_iqClock.resetOrigin();
                m_deadline.stop();
            }
            else if (m_pi.state() == QAbstractSocket::UnconnectedState)
            {
                connectPi();
            }
            else if (m_header && !m_pending && m_desired != m_active)
            {
                tune();
            }
            else
            {
                m_deadline.start();
            }
        }
    }

    void updateMainFrequency(quint64 session, quint64 revision, qint64 hz)
    {
        if (m_gui && session == m_mainSession && revision == m_mainRevision)
        {
            setMainFrequency(hz, true);
        }
    }

    void setMainFrequency(qint64 hz, bool confirmed)
    {
        const bool frequencyChanged = hz != m_mainHz;
        const bool confirmationChanged = confirmed != m_mainConfirmed;
        const auto dialDelta = hz - m_mainHz;
        const bool sstvFineTune = m_sstvDemodulating && frequencyChanged && std::abs(dialDelta) <= 100;
        if (sstvFineTune)
        {
            m_sstv->retune(m_sideband == Sideband::Usb ? dialDelta : -dialDelta);
        }
        if (frequencyChanged)
        {
            cancelStreamTx();
            stopFt();
        }
        else if (!confirmed && m_ft && m_ftTxAuthorized)
        {
            disarmFt();
        }
        m_mainConfirmed = confirmed;
        m_mainHz = hz;
        if (frequencyChanged || confirmationChanged)
        {
            updateDemodulator(frequencyChanged, sstvFineTune);
            startFt();
            sendFtState();
        }
        send({{QStringLiteral("type"), QStringLiteral("main")},
              {QStringLiteral("hz"), static_cast<double>(hz)},
              {QStringLiteral("confirmed"), confirmed}});
    }

    void updateMainStatus(quint64 session, quint64 revision, const QString& text)
    {
        if (m_gui && session == m_mainSession && revision == m_mainRevision)
        {
            sendMainStatus(text);
        }
    }

    void updateDemodulator(bool reset = true, bool sstvFineTune = false)
    {
        const qint64 offset = m_mainHz - m_center;
        const bool usable = !m_rxPaused && !m_rxMeasurementId && m_active && m_active == m_desired && m_mainHz > 0;
        const bool receiving = usable && m_streamAudio && std::abs(offset) + m_rxFilter.highHz <= Spectrum::usableHalfWidthHz;
        const bool digitalUsable = usable && std::abs(offset) + RxFilterSettings::maximumHz <= Spectrum::usableHalfWidthHz;
        const bool ftReceiving = digitalUsable && m_ftMode;
        const bool rttyReceiving = digitalUsable && m_rtty;
        const bool sstvReceiving = digitalUsable && m_sstv;
        const bool sstvTransition = sstvReceiving != m_sstvDemodulating;
        if (m_sstvDemodulating && !sstvReceiving)
        {
            m_sstvUpload.reset();
        }
        if (m_sstv && m_sstvDemodulating && (!sstvReceiving || (reset && !sstvFineTune)))
        {
            m_sstv->reset();
        }
        if (m_rttyDemodulating && (reset || !rttyReceiving))
        {
            resetRtty();
        }
        if (reset || receiving != m_demodulating)
        {
            m_audioCount = 0;
            if (m_streamAudio)
            {
                send({{QStringLiteral("type"), QStringLiteral("audio-reset")}});
            }
        }
        if (receiving || ftReceiving || rttyReceiving || sstvReceiving)
        {
            if (reset || (!m_demodulating && !m_ftDemodulating && !m_rttyDemodulating && !m_sstvDemodulating))
            {
                const auto sideband = m_ftMode ? Sideband::Usb : m_sideband;
                m_demodulator.tune(static_cast<int>(offset), sideband);
            }
            else
            {
                m_demodulator.setFrequencyOffset(static_cast<int>(offset));
                if (receiving && !m_demodulating)
                {
                    m_demodulator.resetVoice();
                }
            }
        }
        m_demodulating = receiving;
        m_ftDemodulating = ftReceiving;
        m_rttyDemodulating = rttyReceiving;
        m_sstvDemodulating = sstvReceiving;
        if (sstvTransition)
        {
            sendSstvState();
        }
        publishNotchFrequency();
    }

    void tuneMain(qint64 lowHz, qint64 highHz)
    {
        ++m_mainRevision;
        const qint64 frequency = m_mainHz >= lowHz && m_mainHz <= highHz ? m_mainHz : std::midpoint(lowHz, highHz);
        setMainFrequency(frequency, false);
        sendMainStatus(QStringLiteral("MAIN wird mit dem IC-7610 synchronisiert …"));
        QMetaObject::invokeMethod(m_mainControl, "tune", Qt::QueuedConnection,
                                  Q_ARG(qint64, lowHz), Q_ARG(qint64, highHz), Q_ARG(quint64, m_mainRevision));
    }

    void tuneMainToBand(const Band& band)
    {
        const auto frequency = m_ftMode ? ftDialFrequencies(band, *m_ftMode).standard : 0;
        if (frequency)
        {
            tuneMain(frequency, frequency);
        }
        else
        {
            tuneMain(band.lowHz, band.highHz);
        }
    }

    void requestMain(const QJsonObject& request)
    {
        const double hz = request.value(QStringLiteral("hz")).toDouble(-1);
        if (!m_active || !std::isfinite(hz) || std::floor(hz) != hz ||
            hz < m_active->displayLowHz || hz > m_active->displayHighHz)
        {
            sendMainStatus(QStringLiteral("MAIN-Frequenz liegt außerhalb des aktiven Spektrums."));
            return;
        }
        const auto frequency = static_cast<qint64>(hz);
        tuneMain(frequency, frequency);
    }

    void stepMain(int steps, qint64 stepHz = mainStepHz)
    {
        if (!m_active || m_mainHz < m_active->displayLowHz || m_mainHz > m_active->displayHighHz)
        {
            return;
        }
        const qint64 minSteps = (m_active->displayLowHz - m_mainHz) / stepHz;
        const qint64 maxSteps = (m_active->displayHighHz - m_mainHz) / stepHz;
        const qint64 allowedSteps = std::clamp<qint64>(steps, minSteps, maxSteps);
        if (allowedSteps != 0)
        {
            const qint64 frequency = m_mainHz + allowedSteps * stepHz;
            tuneMain(frequency, frequency);
        }
    }

    void sendMainStatus(const QString& text)
    {
        send({{QStringLiteral("type"), QStringLiteral("main-status")},
              {QStringLiteral("text"), text}});
    }

    void guiDisconnected()
    {
        QTcpSocket* client = std::exchange(m_gui, nullptr);
        client->deleteLater();
        m_rxProtectedAntenna = -1;
        m_rxReferencePlan.reset();
        if (m_rxMeasurementId)
        {
            finishRxMeasurement(QStringLiteral("Die Verbindung wurde während der RX-Messreihe unterbrochen."));
            return;
        }
        resetDisconnectedGui();
    }

    void resetDisconnectedGui()
    {
        m_rxConfirmed = false;
        m_mainHz = 0;
        m_mainConfirmed = false;
        m_streamAudio = false;
        m_mainControl->cancelPtt();
        cancelStreamTx();
        m_rttyTxId = m_sstvTxId = 0;
        stopFt();
        m_ftMode.reset();
        m_rtty.reset();
        m_rttyReverse = false;
        m_sstv.reset();
        m_sstvMode = QStringLiteral("off");
        m_ftPoll.stop();
        setVoiceEffectsForFt();
        m_clientPttId = 0;
        m_rxPaused = m_txReady = false;
        QMetaObject::invokeMethod(m_mainControl, "stop", Qt::QueuedConnection);
        m_desired = nullptr;
        m_sideband = m_defaultSideband;
        m_retry.stop();
        m_deadline.stop();
        m_pi.abort();
        resetPi();
    }

    void resetPi()
    {
        stopFt();
        m_data.clear();
        resetSpectrum();
        m_index = 0;
        m_iqClock = {};
        m_iqGap = false;
        m_header = false;
        m_active = nullptr;
        m_pending = nullptr;
        m_rxPendingCenter = 0;
        updateDemodulator();
        finishRxMeasurement(QStringLiteral("Der I/Q-Empfang wurde unterbrochen oder SUB wurde neu abgestimmt."));
    }

    void connectPi()
    {
        if (m_rxPaused || m_rxMeasurementId || !m_gui || !m_desired ||
            m_pi.state() != QAbstractSocket::UnconnectedState)
        {
            return;
        }
        m_retry.stop();
        resetPi();
        state(QStringLiteral("connecting"), QStringLiteral("Pi verbinden …"), m_desired);
        m_deadline.start();
        m_pi.connectToHost(m_host, piPort);
    }

    void piDisconnected()
    {
        resetPi();
        m_deadline.stop();
        if (m_gui && m_desired)
        {
            state(QStringLiteral("connecting"), QStringLiteral("Pi-Verbindung unterbrochen"), m_desired);
            m_retry.start();
        }
    }

    void piError(QAbstractSocket::SocketError)
    {
        if (m_gui && m_desired)
        {
            state(QStringLiteral("connecting"), QStringLiteral("Pi: ") + m_pi.errorString(), m_desired);
            m_deadline.stop();
            m_retry.start();
        }
    }

    void piTimeout()
    {
        fault(QStringLiteral("Keine Antwort vom Pi"));
    }

    void fault(const QString& text)
    {
        m_pi.abort();
        resetPi();
        m_deadline.stop();
        if (m_gui && m_desired)
        {
            state(QStringLiteral("error"), text, m_desired);
            m_retry.start();
        }
    }

    void tune()
    {
        if (m_rxPaused || m_rxMeasurementId || !m_desired)
        {
            return;
        }
        if (m_center == m_desired->centerHz)
        {
            activate();
            return;
        }
        m_pending = m_desired;
        m_active = nullptr;
        resetSpectrum();
        updateDemodulator();
        state(QStringLiteral("tuning"), QStringLiteral("SUB wird eingestellt …"), m_pending);
        m_deadline.start();
        m_pi.write("SET SUB " + QByteArray::number(m_pending->centerHz) + '\n');
    }

    void activate()
    {
        resetSpectrum();
        m_samples.reserve(Spectrum::bytes);
        m_active = m_desired;
        updateDemodulator();
        startFt();
        state(QStringLiteral("live"), QStringLiteral("Live"), m_active);
    }

    bool header()
    {
        if (m_data.size() < 24)
        {
            return false;
        }
        const auto* data = reinterpret_cast<const uchar*>(m_data.constData());
        const auto rate = qFromBigEndian<quint32>(data + 8);
        const auto format = qFromBigEndian<quint32>(data + 12);
        const auto center = qFromBigEndian<quint64>(data + 16);
        if (!m_data.startsWith("IC76IQ01") || format != 1 || rate != SsbDemodulator::inputRate ||
            center < 30000 || center > 60000000)
        {
            fault(QStringLiteral("I/Q-Format des Pi wird nicht unterstützt"));
            return false;
        }
        m_data.remove(0, 24);
        m_rate = static_cast<int>(rate);
        m_center = static_cast<int>(center);
        m_header = true;
        m_deadline.stop();
        tune();
        return true;
    }

    bool control(const uchar* payload)
    {
        const auto status = qFromBigEndian<quint32>(payload);
        const auto center = qFromBigEndian<quint64>(payload + 4);
        if ((!m_pending && !m_rxPendingCenter) || center < 30000 || center > 60000000)
        {
            fault(QStringLiteral("Ungültige SUB-Antwort vom Pi"));
            return false;
        }
        m_deadline.stop();
        const Band* requested = m_pending;
        m_pending = nullptr;
        if (static_cast<int>(center) != m_center)
        {
            // Changing SUB restarts capture on the Pi and discards a settling block.
            m_iqClock.resetOrigin();
            m_center = static_cast<int>(center);
        }
        if (m_rxPendingCenter)
        {
            const int target = std::exchange(m_rxPendingCenter, 0);
            rxMeasurementTuned(status == 0 && m_center == target);
            return m_header;
        }
        if (requested != m_desired)
        {
            tune();
        }
        else if (status == 0 && m_center == requested->centerHz)
        {
            activate();
        }
        else
        {
            QString error = QStringLiteral("Pi hat die SUB-Frequenz abgewiesen");
            if (status == 2)
            {
                error = QStringLiteral("SUB kann während des Sendens nicht umgestellt werden");
            }
            state(QStringLiteral("error"), error, requested);
        }
        return true;
    }

    void readPi()
    {
        m_data.append(m_pi.readAll());
        if (!m_header && !header())
        {
            return;
        }

        // Anchor the sample count at the end of the newest complete block in this
        // TCP read. Older blocks in the same read already spent time in the queue.
        const auto steadyBefore = std::chrono::steady_clock::now();
        const auto received = ft8multi::Time::clock::now();
        const auto steadyAfter = std::chrono::steady_clock::now();
        const auto clockReadTime = steadyAfter - steadyBefore;
        int completeBytes = 0;
        auto endIndex = m_index;
        while (m_data.size() - completeBytes >= 12)
        {
            const auto* frame = reinterpret_cast<const uchar*>(m_data.constData() + completeBytes);
            const auto index = qFromBigEndian<quint64>(frame);
            const auto length = qFromBigEndian<quint32>(frame + 8);
            if (index != endIndex || length > maxPiBlock || length % 4 != 0)
            {
                fault(QStringLiteral("I/Q-Rahmen des Pi ist ungültig"));
                return;
            }
            const int payload = length == 0 ? 12 : static_cast<int>(length);
            if (m_data.size() - completeBytes < 12 + payload)
            {
                break;
            }
            endIndex += length / 4;
            completeBytes += 12 + payload;
        }
        // Ignore clock comparisons if this thread was descheduled while reading the clocks.
        if (!m_rxMeasurementId && endIndex != m_index && clockReadTime <= std::chrono::milliseconds(5) &&
            m_iqClock.observeSystemClock(received, steadyBefore + clockReadTime / 2))
        {
            m_iqGap = true;
            m_ftDecodes.clear();
            ++m_ftReceiveRevision;
            if (m_ft && m_ftTxAuthorized)
            {
                disarmFt();
                sendFtNotice(QStringLiteral("error"), QStringLiteral("Die Systemuhr wurde verstellt. FT-TX wurde zurückgesetzt."));
            }
        }

        const auto endAudioSample = static_cast<qint64>(endIndex / iqPerFtSample);
        int offset = 0;
        while (offset < completeBytes)
        {
            const auto* frame = reinterpret_cast<const uchar*>(m_data.constData() + offset);
            const auto length = qFromBigEndian<quint32>(frame + 8);
            const int payload = length == 0 ? 12 : static_cast<int>(length);
            if (length == 0)
            {
                if (!control(frame + 12))
                {
                    return;
                }
            }
            else
            {
                samples(reinterpret_cast<const char*>(frame + 12), payload, m_index, received, endAudioSample);
                m_index += length / 4;
            }
            offset += 12 + payload;
        }
        m_data.remove(0, offset);
        if (!m_rxPaused && m_active && !m_pending && !m_rxPendingCenter)
        {
            m_deadline.start();
        }
    }

    void sendBrowserAudio(std::span<const float> audio)
    {
        for (const float sample : audio)
        {
            const auto pcm = static_cast<qint16>(std::clamp(std::lround(sample * 32768), -32768L, 32767L));
            qToLittleEndian(pcm, m_audioFrame.data() + m_audioCount * 2);
            if (++m_audioCount == audioFrameSamples)
            {
                if (m_gui->bytesToWrite() <= streamQueueLimit)
                {
                    send({{QStringLiteral("type"), QStringLiteral("audio")},
                          {QStringLiteral("pcm"), QString::fromLatin1(m_audioFrame.toBase64())}});
                }
                m_audioCount = 0;
            }
        }
    }

    void resetSpectrum()
    {
        m_samples.clear();
        ++m_spectrumGeneration;
    }

    void sendRxMeasurement(int id, QJsonObject result)
    {
        result.insert(QStringLiteral("type"), QStringLiteral("rx-measurement"));
        result.insert(QStringLiteral("id"), id);
        send(result);
    }

    void sendRxSpurs(int id, const QJsonArray& spurs)
    {
        // Keep each JSON line well below the bridge's line limit without dropping detections.
        constexpr int linesPerMessage = 128;
        for (int first = 0; first < spurs.size(); first += linesPerMessage)
        {
            QJsonArray lines;
            const int end = std::min(first + linesPerMessage, spurs.size());
            for (int index = first; index < end; ++index)
            {
                lines.append(spurs[index]);
            }
            sendRxMeasurement(id, {{QStringLiteral("phase"), QStringLiteral("spurs")},
                                   {QStringLiteral("step"), m_rxMeasurementStep},
                                   {QStringLiteral("first"), first}, {QStringLiteral("lines"), lines}});
        }
    }

    void completeRxMeasurement()
    {
        const int id = std::exchange(m_rxMeasurementId, 0);
        if (!m_rxMeasuringAntenna && m_rxMeasurementStep == m_rxPlan.count() &&
            m_rxMeasurementError.isEmpty() && m_rxRestoreError.isEmpty())
        {
            m_rxReferencePlan = m_rxPlan;
        }
        m_rxCapturing = false;
        m_rxPendingCenter = 0;
        m_rxMeasurementTimer.stop();
        m_rxCapture.clear();
        if (!m_gui)
        {
            resetDisconnectedGui();
            return;
        }
        if (m_header && !m_rxPaused && m_desired && m_center == m_desired->centerHz)
        {
            activate();
        }
        else if (m_header)
        {
            m_active = nullptr;
            tune();
        }
        sendRxMeasurement(id, {{QStringLiteral("phase"), QStringLiteral("done")},
                               {QStringLiteral("error"), m_rxMeasurementError},
                               {QStringLiteral("radio_cause"), m_rxMeasurementError.isEmpty() && m_rxRestoreError.isEmpty()
                                   ? QString() : m_rxRadioCause},
                               {QStringLiteral("restore_error"), m_rxRestoreError}});
    }

    void restoreRxMeasurementFrequency()
    {
        m_rxPhase = RxSweepPhase::RestoringFrequency;
        if (!m_header)
        {
            // When the I/Q connection has dropped, its normal reconnect selects the GUI band.
            completeRxMeasurement();
        }
        else if (m_center == m_rxResumeCenter)
        {
            completeRxMeasurement();
        }
        else
        {
            requestRxMeasurementCenter(m_rxResumeCenter);
        }
    }

    void logRxMeasurement(const QString& message)
    {
        const QString detail = m_rxRadioCause.isEmpty() ? message : message + QLatin1Char(' ') + m_rxRadioCause;
        const QString entry = QStringLiteral("RX-Messung: %1, SUB %2 Hz, Schritt %3/%4: %5")
            .arg(m_rxMeasuringAntenna ? QStringLiteral("Antenne") : QStringLiteral("50 Ohm"))
            .arg(m_center).arg(std::min(m_rxMeasurementStep + 1, m_rxPlan.count())).arg(m_rxPlan.count()).arg(detail);
        qWarning().noquote() << entry;
        m_settings.setValue(QStringLiteral("rx-diagnostics/last-event"),
            QDateTime::currentDateTimeUtc().toString(Qt::ISODate) + QLatin1Char(' ') + entry);
    }

    void updateRxMeasurementRadio(const QString& phase, const QString& cause)
    {
        if (phase == QStringLiteral("rx"))
        {
            resumeRxMeasurement();
            return;
        }

        if (!cause.isEmpty() && m_rxRadioCause.isEmpty())
        {
            m_rxRadioCause = cause;
        }
        if (phase == QStringLiteral("offline"))
        {
            if (m_rxPhase == RxSweepPhase::RestoringSettings || m_rxPhase == RxSweepPhase::RecoveringRadio)
            {
                return;
            }
            if (m_rxPhase == RxSweepPhase::Measuring && !m_rxRecoveryUsed)
            {
                m_rxRecoveryUsed = true;
                m_rxPhase = RxSweepPhase::RecoveringRadio;
                ++m_rxCaptureRevision;
                m_rxCapturing = false;
                m_rxCapture.clear();
                m_rxMeasurementTimer.start(rxRadioRecoveryMs);
                logRxMeasurement(QStringLiteral("CI-V-Verbindung unterbrochen; erneute Aufnahme nach RX-Bestätigung."));
                sendRxMeasurement(m_rxMeasurementId, rxMeasurementPoint(QStringLiteral("recovering")));
                return;
            }
        }

        finishRxMeasurement(phase == QStringLiteral("tx")
            ? QStringLiteral("Der IC-7610 hat während der RX-Messung TX gemeldet.")
            : QStringLiteral("Das Funkgerät hat den bestätigten Empfang verlassen."));
    }

    void resumeRxMeasurement()
    {
        if (!m_rxMeasurementId || m_rxPhase != RxSweepPhase::RecoveringRadio || !m_rxConfirmed || m_rxAnalysisBusy)
        {
            return;
        }
        if (!m_header || m_center != m_rxPlan.center(m_rxMeasurementStep))
        {
            finishRxMeasurement(QStringLiteral("Der I/Q-Empfang wurde unterbrochen oder SUB wurde neu abgestimmt."));
            return;
        }
        logRxMeasurement(QStringLiteral("Empfang über CI-V erneut bestätigt; Messpunkt wird wiederholt."));
        m_rxRadioCause.clear();
        m_rxPhase = RxSweepPhase::Measuring;
        rxMeasurementStep();
    }

    void restoreRxMeasurementSettings()
    {
        m_rxPhase = RxSweepPhase::RestoringSettings;
        m_rxCapturing = false;
        m_rxCapture.clear();
        m_rxMeasurementTimer.start(rxRestoreSettingsMs);
        sendRxMeasurement(m_rxMeasurementId, {{QStringLiteral("phase"), QStringLiteral("restoring")}});
        QMetaObject::invokeMethod(m_mainControl, "finishRxMeasurement", Qt::QueuedConnection,
            Q_ARG(quint64, m_mainSession), Q_ARG(int, m_rxMeasurementId));
    }

    void finishRxMeasurement(const QString& error)
    {
        if (!m_rxMeasurementId)
        {
            return;
        }
        if (m_rxMeasurementError.isEmpty())
        {
            m_rxMeasurementError = error;
            logRxMeasurement(error);
        }
        switch (m_rxPhase)
        {
        case RxSweepPhase::Measuring:
        case RxSweepPhase::RecoveringRadio:
            restoreRxMeasurementSettings();
            break;
        case RxSweepPhase::Preparing:
        case RxSweepPhase::Tuning:
            if (!m_rxPendingCenter)
            {
                restoreRxMeasurementFrequency();
            }
            break;
        case RxSweepPhase::RestoringSettings:
            // Finish restoring the current band before tuning back.
            break;
        case RxSweepPhase::RestoringFrequency:
            if (!m_rxPendingCenter)
            {
                completeRxMeasurement();
            }
            break;
        }
    }

    void rxMeasurementTimeout()
    {
        if (m_rxPhase == RxSweepPhase::RestoringSettings)
        {
            rxMeasurementRestored(m_mainSession, m_rxMeasurementId,
                QStringLiteral("Die Wiederherstellung der SUB-Einstellungen wurde nicht bestätigt."));
        }
        else if (m_rxPhase == RxSweepPhase::RecoveringRadio)
        {
            finishRxMeasurement(QStringLiteral("Der Empfang konnte nach der CI-V-Unterbrechung nicht erneut bestätigt werden."));
        }
        else if (m_rxPendingCenter)
        {
            // Discard the connection so a late reply cannot be mistaken for a new tune.
            fault(QStringLiteral("Zeitüberschreitung beim Abstimmen von SUB."));
        }
        else
        {
            finishRxMeasurement(QStringLiteral("Zeitüberschreitung bei der RX-Messung."));
        }
    }

    void requestRxMeasurementCenter(int centerHz)
    {
        m_rxPendingCenter = centerHz;
        m_rxMeasurementTimer.start(8000);
        m_deadline.start();
        m_pi.write("SET SUB " + QByteArray::number(centerHz) + '\n');
    }

    void tuneRxMeasurement()
    {
        m_rxPhase = RxSweepPhase::Tuning;
        const int center = m_rxPlan.center(m_rxMeasurementStep);
        sendRxMeasurement(m_rxMeasurementId, {{QStringLiteral("phase"), QStringLiteral("tuning")},
                                              {QStringLiteral("center_hz"), center},
                                              {QStringLiteral("step"), m_rxMeasurementStep},
                                              {QStringLiteral("total"), m_rxPlan.count()}});
        requestRxMeasurementCenter(center);
    }

    void rxMeasurementPrepared(quint64 session, int id, int antenna, const QString& error)
    {
        if (id != m_rxMeasurementId || session != m_mainSession || m_rxPhase != RxSweepPhase::Preparing)
        {
            return;
        }
        if (!error.isEmpty())
        {
            finishRxMeasurement(error);
            return;
        }
        if (antenna != m_rxProtectedAntenna)
        {
            finishRxMeasurement(QStringLiteral("Bitte denselben SUB-Antenneneingang wie bei der 50-Ω-Messung auswählen."));
            return;
        }
        m_rxReferenceAntenna = antenna;
        tuneRxMeasurement();
    }

    void rxMeasurementTuned(bool confirmed)
    {
        if (m_rxPhase == RxSweepPhase::RestoringFrequency)
        {
            if (!confirmed)
            {
                if (!m_rxRestoreError.isEmpty())
                {
                    m_rxRestoreError += QLatin1Char(' ');
                }
                m_rxRestoreError += QStringLiteral("Die ursprüngliche SUB-Frequenz wurde nicht bestätigt.");
                // The normal stream startup will retry selection of the GUI band.
                m_pi.abort();
                resetPi();
                return;
            }
            completeRxMeasurement();
        }
        else if (!confirmed)
        {
            finishRxMeasurement(QStringLiteral("Der IC-7610 hat die Messfrequenz nicht bestätigt."));
        }
        else if (!m_rxMeasurementError.isEmpty())
        {
            restoreRxMeasurementFrequency();
        }
        else
        {
            m_rxPhase = RxSweepPhase::Measuring;
            rxMeasurementStep();
        }
    }

    void rxMeasurementRestored(quint64 session, int id, const QString& error)
    {
        if (id != m_rxMeasurementId || session != m_mainSession || m_rxPhase != RxSweepPhase::RestoringSettings)
        {
            return;
        }
        if (!error.isEmpty() || !m_rxMeasurementError.isEmpty() || m_rxMeasurementStep == m_rxPlan.count())
        {
            m_rxRestoreError = error;
            if (!error.isEmpty())
            {
                logRxMeasurement(error);
            }
            restoreRxMeasurementFrequency();
        }
        else
        {
            tuneRxMeasurement();
        }
    }

    void nextRxMeasurementStep()
    {
        ++m_rxMeasurementStep;
        m_rxRecoveryUsed = false;
        if (m_rxPlan.preamp(m_rxMeasurementStep) == 0)
        {
            restoreRxMeasurementSettings();
        }
        else
        {
            rxMeasurementStep();
        }
    }

    QJsonObject rxMeasurementPoint(const QString& phase) const
    {
        return {{QStringLiteral("phase"), phase},
                {QStringLiteral("step"), m_rxMeasurementStep},
                {QStringLiteral("total"), m_rxPlan.count()},
                {QStringLiteral("center_hz"), m_center},
                {QStringLiteral("low_hz"), m_rxPlan.low(m_rxMeasurementStep)},
                {QStringLiteral("high_hz"), m_rxPlan.high(m_rxMeasurementStep)},
                {QStringLiteral("preamp"), m_rxPlan.preamp(m_rxMeasurementStep)}};
    }

    void rxMeasurementStep()
    {
        ++m_rxCaptureRevision;
        m_rxCapturing = false;
        m_rxMeasurementTimer.start(8000);
        sendRxMeasurement(m_rxMeasurementId, rxMeasurementPoint(QStringLiteral("setting")));
        QMetaObject::invokeMethod(m_mainControl, "configureRxMeasurement", Qt::QueuedConnection,
            Q_ARG(quint64, m_mainSession), Q_ARG(int, m_rxMeasurementId), Q_ARG(int, m_rxMeasurementStep),
            Q_ARG(int, m_center), Q_ARG(int, m_rxReferenceAntenna), Q_ARG(int, m_rxPlan.preamp(m_rxMeasurementStep)));
    }

    void rxMeasurementConfigured(quint64 session, int id, int step, bool unsupported, const QString& error)
    {
        if (id != m_rxMeasurementId || session != m_mainSession || step != m_rxMeasurementStep ||
            m_rxPhase != RxSweepPhase::Measuring)
        {
            return;
        }
        if (!error.isEmpty())
        {
            finishRxMeasurement(error);
            return;
        }
        if (unsupported)
        {
            auto point = rxMeasurementPoint(QStringLiteral("skipped"));
            point.insert(QStringLiteral("bands"),
                         Spectrum::rxBandSections(m_rxPlan.low(step), m_rxPlan.high(step)));
            sendRxMeasurement(id, point);
            nextRxMeasurementStep();
            return;
        }

        // Let captured I/Q blocks from the previous front-end setting drain first.
        QTimer::singleShot(250, this, [this, session, id, step, revision = m_rxCaptureRevision] {
            if (id == m_rxMeasurementId && session == m_mainSession && step == m_rxMeasurementStep &&
                revision == m_rxCaptureRevision &&
                m_rxPhase == RxSweepPhase::Measuring)
            {
                m_rxCapture.reserve(rxCaptureBytes());
                m_rxCapturing = true;
            }
        });
    }

    bool rxGuideLocked() const
    {
        return m_rxProtectionLocked || m_rxProtectionPending;
    }

    void sendRxProtection(int id, int antenna, const QString& error)
    {
        sendRxMeasurement(id, {{QStringLiteral("phase"), QStringLiteral("protection")},
                               {QStringLiteral("locked"), rxGuideLocked()},
                               {QStringLiteral("antenna"), antenna}, {QStringLiteral("error"), error}});
    }

    void rxProtectionChanged(int id, bool locked, int antenna, const QString& error)
    {
        m_rxProtectionPending = false;
        m_rxProtectionLocked = locked;
        m_rxProtectedAntenna = m_gui ? antenna : -1;
        sendRxProtection(id, antenna, error);
        sendFtState();
    }

    void requestRxProtection(int id, bool enable)
    {
        if (m_rxProtectionPending || m_rxMeasurementId)
        {
            sendRxProtection(id, -1, QStringLiteral("Bitte warten, bis der laufende Schritt beendet ist."));
            return;
        }
        if (!m_rxConfirmed || m_rxPaused || m_clientPttId || streamTxBusy() || m_ftRadio ||
            m_ftTxAuthorized || m_ftArmed || m_ftDisarmRequest)
        {
            sendRxProtection(id, -1, QStringLiteral("Bitte zuerst alle Sendefunktionen beenden und auf Empfang warten."));
            return;
        }
        m_rxProtectionPending = true;
        m_rxProtectedAntenna = -1;
        m_rxReferencePlan.reset();
        sendFtState();
        QMetaObject::invokeMethod(m_mainControl, [control = m_mainControl, session = m_mainSession, id, enable] {
            control->setRxProtection(session, id, enable);
        }, Qt::QueuedConnection);
    }

    void handleRxMeasurement(const QJsonObject& request)
    {
        const int id = request.value(QStringLiteral("id")).toInt();
        const auto action = request.value(QStringLiteral("action")).toString();
        if (id <= 0)
        {
            return;
        }
        if (action == QStringLiteral("protect") || action == QStringLiteral("release"))
        {
            requestRxProtection(id, action == QStringLiteral("protect"));
            return;
        }
        if (action == QStringLiteral("cancel") && id == m_rxMeasurementId)
        {
            finishRxMeasurement(QStringLiteral("RX-Messreihe abgebrochen."));
        }
        const bool antenna = action == QStringLiteral("antenna");
        if (action != QStringLiteral("reference") && !antenna)
        {
            return;
        }
        const RxScanPlan plan{request.value(QStringLiteral("start_hz")).toInt(),
                              request.value(QStringLiteral("stop_hz")).toInt(),
                              Spectrum::rxScanStepHz(m_rate)};
        QString error;
        if (!plan.valid() && m_rate > 0)
        {
            error = QStringLiteral("Wähle einen gültigen Frequenzbereich von 0,030 bis 60 MHz.");
        }
        else if (m_rxMeasurementId || m_rxAnalysisBusy || m_rxProtectionPending)
        {
            error = QStringLiteral("Eine RX-Messung läuft noch.");
        }
        else if (!m_rxProtectionLocked || m_rxProtectedAntenna < 0)
        {
            error = QStringLiteral("Bitte den Sendeschutz im RX-Messassistenten zuerst bestätigen.");
        }
        else if (!m_rxConfirmed || m_rxPaused || m_clientPttId || streamTxBusy() || m_ftRadio)
        {
            error = QStringLiteral("Das Funkgerät muss sich im bestätigten Empfang befinden.");
        }
        else if (m_ftTxAuthorized || m_ftArmed || m_ftDisarmRequest)
        {
            error = QStringLiteral("Bitte FT-Senden beenden, bevor die RX-Messung startet.");
        }
        else if (!m_active || m_active != m_desired || m_pending || !plan.valid())
        {
            error = QStringLiteral("Bitte warten, bis der I/Q-Empfang bereit ist.");
        }
        else if (antenna && m_rxReferencePlan != plan)
        {
            error = QStringLiteral("Die Antennenmessung braucht eine abgeschlossene 50-Ω-Referenz mit demselben Frequenzbereich.");
        }
        if (!error.isEmpty())
        {
            sendRxMeasurement(id, {{QStringLiteral("phase"), QStringLiteral("done")}, {QStringLiteral("error"), error}});
            return;
        }

        m_rxMeasurementId = id;
        m_rxMeasuringAntenna = antenna;
        m_rxPlan = plan;
        if (!antenna)
        {
            m_rxReferencePlan.reset();
        }
        m_rxMeasurementStep = 0;
        m_rxRecoveryUsed = false;
        m_rxRadioCause.clear();
        m_rxResumeCenter = m_center;
        m_rxMeasurementError.clear();
        m_rxRestoreError.clear();
        m_rxPhase = RxSweepPhase::Preparing;
        sendRxMeasurement(id, {{QStringLiteral("phase"), QStringLiteral("started")},
                               {QStringLiteral("step_hz"), plan.stepHz},
                               {QStringLiteral("seconds"), RxScanPlan::captureSeconds},
                               {QStringLiteral("sample_rate"), m_rate},
                               {QStringLiteral("total"), plan.count()}});
        stopFt();
        resetSpectrum();
        updateDemodulator();
        m_rxMeasurementTimer.start(8000);
        QMetaObject::invokeMethod(m_mainControl, "prepareRxMeasurement", Qt::QueuedConnection,
            Q_ARG(quint64, m_mainSession), Q_ARG(int, id));
    }

    int rxCaptureBytes() const { return m_rate * RxScanPlan::captureSeconds * 4; }

    void captureRxMeasurement(const char* data, int length)
    {
        if (!m_rxCapturing)
        {
            return;
        }
        const int target = rxCaptureBytes();
        m_rxCapture.append(data, std::min(length, target - m_rxCapture.size()));
        if (m_rxCapture.size() != target)
        {
            return;
        }

        m_rxCapturing = false;
        m_rxAnalysisBusy = true;
        QMetaObject::invokeMethod(m_spectrum, [this, spectrum = m_spectrum, capture = std::exchange(m_rxCapture, {}),
                                             center = m_center, rate = m_rate, session = m_mainSession,
                                             id = m_rxMeasurementId, step = m_rxMeasurementStep,
                                             revision = m_rxCaptureRevision, low = m_rxPlan.low(m_rxMeasurementStep),
                                             high = m_rxPlan.high(m_rxMeasurementStep)] {
            auto result = spectrum->measureRx(capture, center, rate, low, high);
            QMetaObject::invokeMethod(this, [this, session, id, step, revision, result = std::move(result)]() mutable {
                m_rxAnalysisBusy = false;
                if (session != m_mainSession || id != m_rxMeasurementId || step != m_rxMeasurementStep ||
                    revision != m_rxCaptureRevision || m_rxPhase != RxSweepPhase::Measuring)
                {
                    resumeRxMeasurement();
                    return;
                }
                if (result.isEmpty())
                {
                    finishRxMeasurement(QStringLiteral("Die I/Q-Aufnahme konnte nicht ausgewertet werden."));
                    return;
                }
                const auto spurs = result.take(QStringLiteral("spurs")).toArray();
                sendRxSpurs(id, spurs);
                auto point = rxMeasurementPoint(QStringLiteral("result"));
                point.insert(QStringLiteral("spur_count"), spurs.size());
                for (auto value = result.constBegin(); value != result.constEnd(); ++value)
                {
                    point.insert(value.key(), value.value());
                }
                sendRxMeasurement(id, point);
                nextRxMeasurementStep();
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }

    void queueSpectrum()
    {
        // Keep at most one frame in flight so slow consumers cannot delay live spectra.
        if (m_spectrumBusy || !m_gui || m_gui->bytesToWrite() > streamQueueLimit)
        {
            return;
        }
        m_spectrumBusy = true;
        QMetaObject::invokeMethod(m_spectrum, [this, spectrum = m_spectrum, samples = m_samples,
                                             band = m_active, center = m_center, rate = m_rate,
                                             mainHz = m_mainHz, generation = m_spectrumGeneration] {
            auto frames = spectrum->render(samples, *band, center, rate, mainHz, zoomHalfSpanHz);
            QMetaObject::invokeMethod(this, [this, frames = std::move(frames), generation, mainHz] {
                m_spectrumBusy = false;
                if (generation != m_spectrumGeneration || !m_gui || m_gui->bytesToWrite() > streamQueueLimit)
                {
                    return;
                }
                m_gui->write(frames.wide);
                if (mainHz == m_mainHz && !frames.zoom.isEmpty())
                {
                    m_gui->write(frames.zoom);
                }
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }

    void samples(const char* data, int length, quint64 firstIq, ft8multi::Time received, qint64 endAudioSample)
    {
        if (m_rxPaused || !m_active || (!m_gui && !m_rxMeasurementId))
        {
            return;
        }
        if (m_rxMeasurementId)
        {
            if (m_rxCapturing && std::all_of(data, data + length, [](char byte) { return byte == 0; }))
            {
                finishRxMeasurement(QStringLiteral("Der I/Q-Empfang wurde unterbrochen oder SUB wurde neu abgestimmt."));
            }
            else
            {
                captureRxMeasurement(data, length);
            }
            return;
        }
        // The IC-7610 supplies zeroed I/Q during TX, including before the CI-V status arrives.
        if (std::all_of(data, data + length, [](char byte) { return byte == 0; }))
        {
            resetSpectrum();
            m_iqGap = true;
            m_iqClock.resetOrigin();
            m_demodulator.clearNotchDetection();
            publishNotchFrequency();
            return;
        }
        m_iqClock.establishOrigin(received, endAudioSample);
        if (m_demodulating || m_ftDemodulating || m_rttyDemodulating || m_sstvDemodulating)
        {
            if (std::exchange(m_iqGap, false))
            {
                resetRtty();
                if (m_sstvDemodulating)
                {
                    m_sstv->reset();
                }
                m_demodulator.tune(static_cast<int>(m_mainHz - m_center), m_ftMode ? Sideband::Usb : m_sideband);
            }
            const auto firstInput = firstIq - m_demodulator.pendingIqSamples();
            const bool digital = m_ftDemodulating || m_rttyDemodulating || m_sstvDemodulating;
            sendBrowserAudio(m_demodulator.process(data, length, m_demodulating, digital));
            if (m_ftDemodulating)
            {
                submitFtAudio(firstInput, m_demodulator.digitalAudio());
            }
            else if (m_rttyDemodulating)
            {
                m_rtty->push(m_demodulator.digitalAudio());
                if (!m_rttyText.isEmpty())
                {
                    send({{QStringLiteral("type"), QStringLiteral("rtty-text")},
                          {QStringLiteral("band"), m_active->id},
                          {QStringLiteral("dial_hz"), static_cast<double>(m_mainHz)},
                          {QStringLiteral("text"), QString::fromLatin1(m_rttyText)}});
                    m_rttyText.clear();
                }
            }
            else if (m_sstvDemodulating)
            {
                const auto audio = m_demodulator.digitalAudio();
                m_sstvPcm.resize(audio.size());
                std::ranges::transform(audio, m_sstvPcm.begin(), [](float sample) {
                    return static_cast<std::int16_t>(std::lround(std::clamp(sample * 32768.0f, -32768.0f, 32767.0f)));
                });
                m_sstv->push(m_sstvPcm.data(), m_sstvPcm.size());
            }
            publishNotchFrequency();
        }

        // The hop is set by the I/Q sample clock, independently of TCP block boundaries.
        const int hopBytes = m_rate / spectrumFps * 4;
        while (length > 0)
        {
            const int count = std::min(length, Spectrum::bytes - m_samples.size());
            m_samples.append(data, count);
            data += count;
            length -= count;
            if (m_samples.size() == Spectrum::bytes)
            {
                queueSpectrum();
                m_samples.remove(0, hopBytes);
            }
        }
    }

    void submitFtAudio(quint64 firstIq, std::span<const float> audio)
    {
        const auto sampleZero = m_iqClock.sampleZero();
        if (!m_ft || !sampleZero || audio.empty())
        {
            return;
        }
        const auto firstAudio = *sampleZero + static_cast<qint64>(firstIq / iqPerFtSample);
        m_ftPcm.resize(audio.size());
        std::transform(audio.begin(), audio.end(), m_ftPcm.begin(), [](float sample) {
            return static_cast<ft8multi::Sample>(std::clamp(std::lround(sample * 32768), -32768L, 32767L));
        });
        const bool submitted = m_ft->submit_audio(firstAudio, m_ftPcm);
        if (!submitted && !m_ftAudioRejectionLogged)
        {
            m_ftAudioRejectionLogged = true;
            qWarning("FT-RX: Audioblock abgewiesen");
        }
    }

    QSettings m_settings;
    std::unique_ptr<ft8multi::Transceiver> m_ft;
    QThreadPool m_ftCleanup;
    QTimer m_adifTimer;
    bool m_adifMaintenance = false;
    ft8multi::AutoMode m_adifResumeAuto = ft8multi::AutoMode::Off;
    std::chrono::steady_clock::time_point m_ftLastCommand{};
    std::vector<ft8multi::Sample> m_ftPcm;
    bool m_ftAudioRejectionLogged = false;
    struct FtRadio
    {
        quint64 token;
        quint64 id;
        bool started = false;
        bool cancelled = false;
    };
    ft8multi::Config m_ftConfig;
    int m_ft4ParallelQsos = 1;
    int m_ft8ParallelQsos = 1;
    std::optional<ft8multi::Mode> m_ftMode;
    std::optional<FtRadio> m_ftRadio;
    QTimer m_ftPoll;
    std::chrono::steady_clock::time_point m_ftStateSent{};
    std::optional<ft8multi::TxTiming> m_ftTxTiming;
    std::deque<std::pair<quint64, ft8multi::Decode>> m_ftDecodes;
    quint32 m_ftReceiveRevision = 0;
    quint64 m_ftNextDecodeId = 0;
    quint64 m_ftNextTxToken = 0;
    quint64 m_ftNextRequest = 0;
    quint64 m_ftDisarmRequest = 0;
    QHash<quint64, QJsonObject> m_ftAutoRequests;
    ft8multi::State m_ftState = ft8multi::State::Receiving;
    ft8multi::AutoMode m_ftAuto = ft8multi::AutoMode::Off;
    QString m_ftPeer;
    unsigned m_ftRetries = 0;
    std::vector<ft8multi::QsoStatus> m_ftActiveQsos;
    bool m_ftArmed = false;
    bool m_ftTxAuthorized = false;
    int m_ftLevel = 25;
    QString m_host;
    QString m_radioAddress;
    int m_volume = 35;
    bool m_streamAudio = false;
    QByteArray m_audioFrame = QByteArray(audioFrameSamples * 2, Qt::Uninitialized);
    int m_audioCount = 0;
    Sideband m_defaultSideband = Sideband::Lsb;
    Sideband m_sideband = Sideband::Lsb;
    RxFilterSettings m_rxFilter;
    int m_nrPercent = 0;
    NotchMode m_notchMode = NotchMode::Off;
    int m_notchHz = RxNotch::defaultHz;
    int m_reportedNotchHz = 0;
    SsbDemodulator m_demodulator;
    QThread m_mainThread;
    MainControl* m_mainControl = new MainControl;
    QTcpServer m_server;
    QTcpSocket* m_gui = nullptr;
    QTcpSocket m_pi;
    QTimer m_retry;
    QTimer m_deadline;
    QThread m_spectrumThread;
    Spectrum* m_spectrum = nullptr;
    quint64 m_spectrumGeneration = 0;
    bool m_spectrumBusy = false;
    const Band* m_desired = nullptr;
    const Band* m_pending = nullptr;
    const Band* m_active = nullptr;
    QByteArray m_data;
    QByteArray m_samples;
    QByteArray m_rxCapture;
    QTimer m_rxMeasurementTimer;
    RxScanPlan m_rxPlan{};
    std::optional<RxScanPlan> m_rxReferencePlan;
    bool m_rxMeasuringAntenna = false;
    int m_rxMeasurementId = 0;
    bool m_rxProtectionPending = false;
    bool m_rxProtectionLocked = false;
    int m_rxProtectedAntenna = -1;
    int m_rxMeasurementStep = 0;
    int m_rxResumeCenter = 0;
    int m_rxPendingCenter = 0;
    int m_rxReferenceAntenna = -1;
    QString m_rxMeasurementError;
    QString m_rxRestoreError;
    QString m_rxRadioCause;
    quint64 m_rxCaptureRevision = 0;
    bool m_rxRecoveryUsed = false;
    RxSweepPhase m_rxPhase = RxSweepPhase::Preparing;
    bool m_rxCapturing = false;
    bool m_rxConfirmed = false;
    bool m_rxAnalysisBusy = false;
    quint64 m_index = 0;
    IqUtcClock m_iqClock;
    bool m_iqGap = false;
    int m_center = 0;
    int m_rate = 0;
    qint64 m_mainHz = 0;
    quint64 m_mainSession = 0;
    quint64 m_mainRevision = 0;
    bool m_header = false;
    bool m_demodulating = false;
    bool m_ftDemodulating = false;
    bool m_rttyDemodulating = false;
    bool m_rttyReverse = false;
    QByteArray m_rttyText;
    std::unique_ptr<rtty::Decoder> m_rtty;
    bool m_mainConfirmed = false;
    bool m_rxPaused = false;
    bool m_txReady = false;
    quint32 m_clientPttId = 0;
    quint32 m_rttyTxId = 0;
    bool m_sstvDemodulating = false;
    QString m_sstvMode = QStringLiteral("off");
    std::unique_ptr<sstv::Decoder> m_sstv;
    std::vector<std::int16_t> m_sstvPcm;
    std::unique_ptr<SstvUpload> m_sstvUpload;
    quint32 m_sstvTxId = 0;
};
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("kmcontrol"));
    QCoreApplication::setApplicationName(QStringLiteral("kmcontrol-backend"));
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("I/Q-Backend für den IC-7610"));
    parser.addHelpOption();
    const QCommandLineOption pi(QStringLiteral("pi"), QStringLiteral("Adresse des Pi"),
                                QStringLiteral("Host"));
    parser.addOption(pi);
    const QCommandLineOption verbose(QStringLiteral("verbose"), QStringLiteral("Ausführliche Meldungen für die Entwicklung."));
    parser.addOption(verbose);
    const QCommandLineOption ftPttLead(QStringLiteral("ft-ptt-lead-ms"),
                                       QStringLiteral("FT-PTT-Vorlauf in Millisekunden"), QStringLiteral("MS"),
                                       QStringLiteral("280"));
    parser.addOption(ftPttLead);
    parser.process(app);
    if (!parser.isSet(verbose) && !kmcontrol::verboseEnvironment())
    {
        kmcontrol::quietQtMessages();
    }

    bool validLead = false;
    const int pttLeadMs = parser.value(ftPttLead).toInt(&validLead);
    if (!validLead || pttLeadMs < 0 || pttLeadMs > 1000)
    {
        qCritical("FT-PTT-Vorlauf muss zwischen 0 und 1000 ms liegen.");
        return 1;
    }
    Backend backend(parser.value(pi), pttLeadMs);
    if (!backend.start())
    {
        return 1;
    }
    std::signal(SIGINT, requestStop);
    std::signal(SIGTERM, requestStop);
    QTimer signalTimer;
    QObject::connect(&signalTimer, &QTimer::timeout, &app, [&app] {
        if (stopRequested)
        {
            app.quit();
        }
    });
    signalTimer.start(50);
    return app.exec();
}
