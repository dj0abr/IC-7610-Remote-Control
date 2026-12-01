#pragma once

#include <QByteArray>
#include <QString>
#include <QtCore/qlogging.h>
#include <cstdio>

namespace kmcontrol
{
inline bool verboseEnvironment()
{
    return qgetenv("KMCONTROL_VERBOSE") == "1";
}

inline void quietQtMessages()
{
    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& context, const QString& message) {
        if (type == QtCriticalMsg || type == QtFatalMsg)
        {
            const auto formatted = qFormatLogMessage(type, context, message).toLocal8Bit();
            std::fprintf(stderr, "%s\n", formatted.constData());
        }
    });
}
}
