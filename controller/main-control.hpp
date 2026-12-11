#pragma once

#include "icom-lan.hpp"
#include "rtty/rtty.hpp"
#include "sstv/sstv.hpp"

#include <libft8multi/libft8multi.hpp>
#include <QMetaType>

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QTimer>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <variant>
#include <vector>

Q_DECLARE_METATYPE(ft8multi::RadioReport)

class MainControl : public QObject
{
    Q_OBJECT

public:
    enum RadioSetting { RfPower, Compressor, Preamp, RadioSettingCount };
    enum class ReceiveMode { Voice, Data, Ft };

    explicit MainControl(QObject* parent = nullptr);
    static constexpr auto rxProtectionKey = "rx-guide/protection";
    // These methods only update input under the mutex and can run in the backend thread.
    void pttInput(quint64 session, quint32 id, const QString& action, bool latched);
    void txAudioInput(quint64 session, quint32 id, QByteArray pcm);
    void cancelPtt();
    using StreamEncoder = std::variant<std::unique_ptr<kmcontrol::rtty::Encoder>,
                                       std::unique_ptr<kmcontrol::sstv::Encoder>>;
    bool openStreamTx(quint64 session, quint32 id, qint64 dialHz, icom::Sideband sideband,
                      StreamEncoder encoder);
    std::optional<std::string> writeRttyTx(quint64 session, quint32 id, std::string_view text, bool finish);
    void controlStreamTx(quint64 session, quint32 id, bool stop);
    void scheduleDigitalTx(quint64 session, quint64 token, qint64 dialHz, ft8multi::Playback playback);
    void setFtTxLevel(int level) { m_ftTxLevel.store(level); }
    void cancelDigitalTx(quint64 id) { m_cancelDigitalId.store(id); }

public slots:
    void start(const QString& address, quint64 session);
    void stop();
    void tune(qint64 lowHz, qint64 highHz, quint64 revision);
    void setRadioSetting(quint64 session, int index, int value);
    void setReceiveMode(quint64 session, icom::Sideband sideband, ReceiveMode mode);
    void bandChanged(quint64 session);
    void setRxProtection(quint64 session, int id, bool enable);
    void prepareRxMeasurement(quint64 session, int id);
    void configureRxMeasurement(quint64 session, int id, int step, int centerHz, int antenna,
                                int preamp, int attenuatorDb, bool ipPlus, bool digiSel, bool fixedLevel);
    void finishRxMeasurement(quint64 session, int id);

signals:
    void rxProtectionChanged(int id, bool locked, int antenna, const QString& error);
    void rxMeasurementPrepared(quint64 session, int id, int antenna, const QString& error);
    void rxMeasurementConfigured(quint64 session, int id, int step, bool unsupported, bool levelConfirmed, const QString& error);
    void rxMeasurementRestored(quint64 session, int id, const QString& error);
    void frequencyChanged(quint64 session, quint64 revision, qint64 hz);
    void statusChanged(quint64 session, quint64 revision, const QString& text);
    void sidebandChanged(quint64 session, bool usb, bool data, const QString& error);
    void radioSettingChanged(quint64 session, int index, int value, const QString& text);
    void rxMeterChanged(quint64 session, int level);
    void txMetersChanged(quint64 session, int power, int swr);
    void txChanged(quint64 session, const QString& phase, bool ready, const QString& text);
    void streamTxChanged(quint64 session, quint32 id, bool sstv, bool sending, const QString& error);
    void sstvTxProgress(quint64 session, quint32 id, unsigned row);
    void digitalTxReported(quint64 session, quint64 token, const ft8multi::RadioReport& report);

private:
    struct TuneRequest
    {
        qint64 lowHz;
        qint64 highHz;
        quint64 revision;

        bool matches(qint64 frequency) const { return frequency >= lowHz && frequency <= highHz; }
    };

    void confirmZeroRfPower();
    QString restoreSubAfterMeasurement();
    void updateRadio();
    struct SettingState
    {
        std::optional<int> requested;
        int value = -1;
        qint64 nextRead = 0;
        QString text;
    };

    void updateRadioSettings(qint64 now);
    void applyFtUsbFilter();
    void applyMainMode();
    void updateMainMode(qint64 now);
    void applyMicGain();
    qint64 writeFrequency(const TuneRequest& request);
    using Clock = std::chrono::steady_clock;

    struct DigitalTx
    {
        quint64 token;
        qint64 dialHz;
        ft8multi::Playback playback;
        Clock::time_point packetAt;
        Clock::time_point deadline;
        std::vector<float> pcm;
        std::size_t position = 0;
        bool keyed = false;
        bool started = false;
    };
    bool processDigitalTx(Clock::time_point now, bool settingWritePending);
    void finishDigitalTx(ft8multi::RadioReport::Status status, std::string detail = {});

    struct PttRequest
    {
        quint32 id = 0;
        bool latched = false;
    };

    struct TxInput
    {
        quint64 session = 0;
        PttRequest ptt;
        Clock::time_point lease;
        Clock::time_point lastAudio;
        std::deque<QByteArray> frames;
    };

    struct StreamRequest
    {
        quint64 session;
        quint32 id;
        qint64 dialHz;
        icom::Sideband sideband;
        Clock::time_point lease;
        Clock::time_point startDeadline;
        bool sstv;
        bool cancelled = false;
    };

    bool processStreamTx(Clock::time_point now, bool settingWritePending);
    void finishStreamTx(const QString& error = {});
    void dropStreamTx(const QString& error);

    PttRequest currentPtt();
    void cancelPtt(quint32 id);
    bool processTx(Clock::time_point now, bool settingWritePending);
    void finishTx(const QString& text = {});
    void updateTxMeters(Clock::time_point now, std::chrono::milliseconds timeout = icom::txMeterTimeout);
    void reportTx(const QString& phase, bool ready, const QString& text = {});

    QTimer* m_timer;
    QString m_address;
    QElapsedTimer m_clock;
    std::unique_ptr<icom::LanRadio> m_radio;
    std::optional<TuneRequest> m_requested;
    std::optional<bool> m_rxPower50MHz;
    struct RxOriginal
    {
        int centerHz;
        int antenna;
        icom::SubRxSettings settings;
        std::optional<icom::SubLevelSettings> level;
    };
    std::optional<RxOriginal> m_rxOriginal;
    int m_rxSeriesId = 0;
    bool m_rxRestorePending = false;
    std::array<SettingState, RadioSettingCount> m_radioSettings{};
    ReceiveMode m_receiveMode = ReceiveMode::Voice;
    struct UsbFilter
    {
        int preset;
        int widthCode;
        std::array<int, 2> twinPbt;
    };
    std::optional<UsbFilter> m_usbFilterBeforeFt;
    std::optional<icom::Sideband> m_sideband;
    bool m_mainModePending = false;
    qint64 m_nextMainModeRead = 0;
    std::optional<qint64> m_micGainDue;
    quint64 m_session = 0;
    quint64 m_completedRevision = 0;
    qint64 m_lastFrequency = 0;
    qint64 m_nextRead = 0;
    qint64 m_retryAfter = 0;
    qint64 m_nextPttRead = 0;
    qint64 m_nextRxMeter = 0;
    bool m_externalTx = false;
    quint32 m_ownedTx = 0;
    Clock::time_point m_txDeadline;
    Clock::time_point m_nextAudio;
    Clock::time_point m_nextTxStatus;
    Clock::time_point m_nextTxMeter;
    std::optional<int> m_pendingPo;
    std::mutex m_txMutex;
    TxInput m_input;
    std::optional<StreamRequest> m_streamRequest;
    StreamEncoder m_streamEncoder;
    bool m_streamKeyed = false;
    Clock::time_point m_streamDrainUntil{};
    std::optional<unsigned> m_lastSstvTxRow;
    std::optional<DigitalTx> m_digitalTx;
    std::atomic<int> m_ftTxLevel{25};
    std::atomic<quint64> m_cancelDigitalId{0};
    QString m_txPhase;
    QString m_txText;
    bool m_txReady = false;
};
