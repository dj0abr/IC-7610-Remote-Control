#include "adif-retention.hpp"

#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <cerrno>
#include <charconv>
#include <stdexcept>
#include <string_view>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace kmcontrol
{
namespace
{
struct QsoTime
{
    QByteArray dateOn, timeOn, dateOff, timeOff;

    static QDateTime utc(const QByteArray& date, const QByteArray& time)
    {
        if (date.size() != 8 || (time.size() != 4 && time.size() != 6))
        {
            return {};
        }
        const auto day = QDate::fromString(QString::fromLatin1(date), QStringLiteral("yyyyMMdd"));
        const auto clock = QTime::fromString(QString::fromLatin1(time),
            time.size() == 4 ? QStringLiteral("HHmm") : QStringLiteral("HHmmss"));
        return QDateTime(day, clock, Qt::UTC);
    }

    QDateTime end() const
    {
        const auto first = utc(dateOn, timeOn);
        auto last = utc(dateOff.isEmpty() ? dateOn : dateOff, timeOff);
        if (last.isValid() && dateOff.isEmpty() && first.isValid() && last < first)
        {
            last = last.addDays(1);
        }
        return last.isValid() ? last : first;
    }

    void set(const QByteArray& tag, std::string_view value)
    {
        QByteArray* destination = nullptr;
        if (tag == "QSO_DATE") destination = &dateOn;
        else if (tag == "TIME_ON") destination = &timeOn;
        else if (tag == "QSO_DATE_OFF") destination = &dateOff;
        else if (tag == "TIME_OFF") destination = &timeOff;
        if (destination)
        {
            *destination = QByteArray(value.data(), static_cast<int>(value.size())).trimmed();
        }
    }
};

QByteArray retainedRecords(const QByteArray& input, const QDateTime& cutoff, bool& expired, bool copy)
{
    const std::string_view bytes(input.constData(), input.size());
    QByteArray output;
    QsoTime qso;
    std::size_t recordStart = 0;
    std::size_t pos = 0;
    const auto keep = [&](std::size_t end) {
        if (copy)
        {
            output.append(bytes.data() + recordStart, static_cast<int>(end - recordStart));
        }
    };
    while ((pos = bytes.find('<', pos)) != std::string_view::npos)
    {
        const auto close = bytes.find('>', pos + 1);
        if (close == std::string_view::npos)
        {
            break;
        }
        auto tag = bytes.substr(pos + 1, close - pos - 1);
        pos = close + 1;
        const auto colon = tag.find(':');
        const auto name = tag.substr(0, colon);
        const auto canonical = QByteArray::fromRawData(name.data(), static_cast<int>(name.size())).trimmed().toUpper();
        if (colon == std::string_view::npos)
        {
            if (canonical == "EOH" || canonical == "EOR")
            {
                const auto stamp = qso.end();
                const bool remove = canonical == "EOR" && stamp.isValid() && stamp < cutoff;
                if (remove)
                {
                    expired = true;
                }
                else
                {
                    keep(pos);
                }
                recordStart = pos;
                qso = {};
            }
            continue;
        }

        tag.remove_prefix(colon + 1);
        const auto length = tag.substr(0, tag.find(':'));
        std::size_t size = 0;
        const auto parsed = std::from_chars(length.data(), length.data() + length.size(), size);
        if (parsed.ec != std::errc{} || parsed.ptr != length.data() + length.size())
        {
            throw std::runtime_error("Ungültige ADIF-Feldlänge.");
        }
        if (size > bytes.size() - pos)
        {
            break; // Preserve an unfinished last record verbatim.
        }
        qso.set(canonical, bytes.substr(pos, size));
        pos += size;
    }
    keep(bytes.size());
    return output;
}
}

AdifRetention retainAdif(const QString& path, const QDateTime& now, bool replace)
{
    const QFileInfo original(path);
    const auto target = original.isSymLink() ? original.canonicalFilePath() : path;
    if (target.isEmpty())
    {
        return AdifRetention::Unchanged;
    }
    const auto encodedPath = QFile::encodeName(target);
    const int fd = ::open(encodedPath.constData(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0 && errno == ENOENT)
    {
        return AdifRetention::Unchanged;
    }
    QFile file(target);
    if (fd < 0 || !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
    {
        if (fd >= 0) ::close(fd);
        throw std::runtime_error("ADIF-Datei konnte nicht geöffnet werden.");
    }
    struct stat status{};
    if (::fstat(fd, &status) != 0 || !S_ISREG(status.st_mode))
    {
        throw std::runtime_error("ADIF-Pfad verweist nicht auf eine reguläre Datei.");
    }
    int locked;
    do
    {
        locked = ::flock(fd, (replace ? LOCK_EX : LOCK_SH) | LOCK_NB);
    }
    while (locked < 0 && errno == EINTR);
    if (locked < 0)
    {
        if (errno == EWOULDBLOCK) return AdifRetention::Busy;
        throw std::runtime_error("ADIF-Datei konnte nicht gesperrt werden.");
    }

    const auto input = file.readAll();
    if (file.error() != QFileDevice::NoError)
    {
        throw std::runtime_error("ADIF-Datei konnte nicht gelesen werden.");
    }
    bool expired = false;
    const auto retained = retainedRecords(input, now.toUTC().addDays(-7), expired, replace);
    if (!expired)
    {
        return AdifRetention::Unchanged;
    }
    if (!replace)
    {
        return AdifRetention::Expired;
    }
    QSaveFile adjusted(target);
    if (!adjusted.open(QIODevice::WriteOnly) || adjusted.write(retained) != retained.size() || !adjusted.commit())
    {
        throw std::runtime_error("ADIF-Datei konnte nicht gekürzt werden.");
    }
    return AdifRetention::Trimmed;
}
}
