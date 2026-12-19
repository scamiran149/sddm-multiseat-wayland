#include <QtCore/QCoreApplication>
#include <QtCore/QFile>
#include <QtCore/QTextStream>
#include <QtNetwork/QLocalSocket>

#include "Auth.h"
#include "AuthMessages.h"
#include "SafeDataStream.h"

#include <csignal>
#include <unistd.h>

namespace {
    void restartSigtermHandler(int) {
        // Simulates SDDM::SignalHandler's SA_RESTART handler that doesn't interrupt blocking calls.
    }

    void fastSigtermHandler(int) {
        _exit(SDDM::Auth::HELPER_AUTH_ERROR);
    }
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments();

    const QString dir = app.applicationDirPath();
    QFile argsFile(dir + QStringLiteral("/last-args.txt"));
    if (argsFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        QTextStream out(&argsFile);
        for (const QString &arg : args)
            out << arg << QLatin1Char('\n');
        out.flush();
    }

    QString socketName;
    qint64 id = -1;
    int pos = args.indexOf(QStringLiteral("--socket"));
    if (pos >= 0 && pos + 1 < args.size())
        socketName = args[pos + 1];
    pos = args.indexOf(QStringLiteral("--id"));
    if (pos >= 0 && pos + 1 < args.size())
        id = args[pos + 1].toLongLong();

    QLocalSocket socket;
    if (!socketName.isEmpty() && id > 0) {
        socket.connectToServer(socketName, QIODevice::ReadWrite | QIODevice::Unbuffered);
        if (socket.waitForConnected(2000)) {
            SDDM::SafeDataStream str(&socket);
            str << SDDM::Msg::HELLO << id;
            str.send();
            socket.waitForBytesWritten(2000);
        }
    }

    struct sigaction restartAct = { };
    restartAct.sa_handler = restartSigtermHandler;
    sigemptyset(&restartAct.sa_mask);
    restartAct.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &restartAct, nullptr);

    // Match HelperApp::doAuth() pre-session fast-cancel handler.
    struct sigaction fastAct = { };
    fastAct.sa_handler = fastSigtermHandler;
    sigemptyset(&fastAct.sa_mask);
    fastAct.sa_flags = 0;
    sigaction(SIGTERM, &fastAct, nullptr);

    QFile readyFile(dir + QStringLiteral("/last-ready.txt"));
    if (readyFile.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        readyFile.write("ready\n");
        readyFile.flush();
    }

    // Block indefinitely until SIGTERM arrives (simulates blocked pam_authenticate).
    for (;;) {
        pause();
    }
}
