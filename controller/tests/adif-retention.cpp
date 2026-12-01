#include "../adif-retention.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>
#include <sys/file.h>

namespace
{
void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

QByteArray readAdif(const QString& path)
{
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), "cannot open log");
    return file.readAll();
}

void writeAdif(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), "cannot write log fixture");
    check(file.write(bytes) == bytes.size(), "incomplete log fixture");
}
}

int main()
{
    using kmcontrol::AdifRetention;
    using kmcontrol::retainAdif;
    try
    {
        QTemporaryDir directory;
        check(directory.isValid(), "cannot create fixture directory");
        const auto path = directory.filePath(QStringLiteral("ft4-ft8.adi"));
        const QDateTime now(QDate(2026, 12, 1), QTime(12, 0), Qt::UTC);
        check(retainAdif(path, now, true) == AdifRetention::Unchanged && !QFile::exists(path),
            "missing log must not be created");

        const QByteArray header = "libFT8 QSO log\n<ADIF_VER:5>3.1.8<EOH>";
        const QByteArray old = "\n<CALL:5>DL1AA<QSO_DATE:8>20261124<TIME_ON:6>115959<EOR>";
        const QByteArray exact = "\n<CALL:5>DL1BB<QSO_DATE:8>20261124<TIME_ON:4>1200<EOR>";
        const QByteArray midnight = "\n<CALL:5>DL1CC<QSO_DATE:8>20261123<TIME_ON:4>2357"
                                    "<TIME_OFF:4>1201<EOR>";
        const QByteArray recent = "\n<call:5>DL1DD<qso_date:8>20261128<time_on:6>090500"
                                  "<comment:15:S>keep <EOR> here<eor>";
        const QByteArray undated = "\n<CALL:5>DL1EE<QSO_DATE:8>20261100<TIME_ON:4>0000<EOR>";
        const QByteArray tail = "\n<QSO_DATE:8>20261115<TIME_ON:4>0000<COMMENT:12>part";
        const QByteArray input = header + old + exact + midnight + recent + undated + tail;
        const QByteArray wanted = header + exact + midnight + recent + undated + tail;
        writeAdif(path, input);

        check(retainAdif(path, now, false) == AdifRetention::Expired && readAdif(path) == input,
            "inspection changed the file or missed an expired QSO");
        QFile snapshot(path);
        check(snapshot.open(QIODevice::ReadOnly), "cannot open old snapshot");
        check(::flock(snapshot.handle(), LOCK_EX | LOCK_NB) == 0, "cannot simulate an active writer");
        check(retainAdif(path, now, false) == AdifRetention::Busy &&
              retainAdif(path, now, true) == AdifRetention::Busy, "a locked log must be left alone");
        check(::flock(snapshot.handle(), LOCK_UN) == 0, "cannot unlock fixture");

        check(retainAdif(path, now, true) == AdifRetention::Trimmed && readAdif(path) == wanted,
            "wrong retained ADIF records");
        check(snapshot.readAll() == input, "an open download must still see the former snapshot");
        check(retainAdif(path, now, true) == AdifRetention::Unchanged, "rewrote log with no expired records");

        const QByteArray malformed = header + old + "\n<COMMENT:x>unknown<EOR>";
        writeAdif(path, malformed);
        bool failed = false;
        try
        {
            retainAdif(path, now, true);
        }
        catch (const std::runtime_error&)
        {
            failed = true;
        }
        check(failed && readAdif(path) == malformed, "unsafe ADIF syntax must not be rewritten");
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
