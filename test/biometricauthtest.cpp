#include <QtCore/QCoreApplication>
#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QTextStream>
#include <QtTest/QSignalSpy>
#include <QtTest/QtTest>

#include "Auth.h"

using SDDM::Auth;

class BiometricAuthTest : public QObject {
    Q_OBJECT

private:
    static QString mockDir() {
        return QCoreApplication::applicationDirPath() + QStringLiteral("/mock-libexec");
    }

    static QStringList readLines(const QString &path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            return {};
        QStringList lines;
        QTextStream in(&file);
        while (!in.atEnd())
            lines.append(in.readLine());
        return lines;
    }

private slots:
    void init() {
        QFile::remove(mockDir() + QStringLiteral("/last-args.txt"));
        QFile::remove(mockDir() + QStringLiteral("/last-ready.txt"));
    }

    void testServiceArgumentAndFastStop() {
        Auth auth;
        QSignalSpy serviceSpy(&auth, &Auth::serviceChanged);
        QSignalSpy errorSpy(&auth, &Auth::error);
        QSignalSpy finishedSpy(&auth, &Auth::finished);

        auth.setUser(QStringLiteral("alice"));
        auth.setService(QStringLiteral("sddm-fingerprint"));
        QCOMPARE(auth.service(), QStringLiteral("sddm-fingerprint"));
        QCOMPARE(serviceSpy.count(), 1);

        auth.insertEnvironment(QStringLiteral("FOO"), QStringLiteral("BAR"));
        auth.clearEnvironment();

        auth.start();
        QVERIFY(auth.isActive());

        const QString readyPath = mockDir() + QStringLiteral("/last-ready.txt");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(readyPath), 3000);

        const QStringList args = readLines(mockDir() + QStringLiteral("/last-args.txt"));
        const int serviceIdx = args.indexOf(QStringLiteral("--service"));
        QVERIFY2(serviceIdx >= 0 && serviceIdx + 1 < args.size(), qPrintable(args.join(QLatin1Char(' '))));
        QCOMPARE(args.at(serviceIdx + 1), QStringLiteral("sddm-fingerprint"));

        QElapsedTimer timer;
        timer.start();
        auth.stop();
        const qint64 elapsedMs = timer.elapsed();

        QVERIFY(!auth.isActive());
        QVERIFY2(elapsedMs < 300, qPrintable(QStringLiteral("Auth::stop() took %1 ms").arg(elapsedMs)));

        QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 1000);
        QCOMPARE(finishedSpy.first().first().value<Auth::HelperExitStatus>(), Auth::HELPER_AUTH_ERROR);

        for (const QList<QVariant> &err : std::as_const(errorSpy)) {
            QVERIFY2(err.at(1).value<Auth::Error>() != Auth::ERROR_INTERNAL,
                     qPrintable(QStringLiteral("Unexpected ERROR_INTERNAL: %1").arg(err.at(0).toString())));
        }
    }

    void testEmptyServiceOmitsFlag() {
        Auth auth;
        QSignalSpy errorSpy(&auth, &Auth::error);

        auth.setUser(QStringLiteral("alice"));
        auth.start();

        const QString readyPath = mockDir() + QStringLiteral("/last-ready.txt");
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(readyPath), 3000);

        const QStringList args = readLines(mockDir() + QStringLiteral("/last-args.txt"));
        QVERIFY(!args.contains(QStringLiteral("--service")));

        QElapsedTimer timer;
        timer.start();
        auth.stop();
        const qint64 elapsedMs = timer.elapsed();

        QVERIFY(!auth.isActive());
        QVERIFY2(elapsedMs < 300, qPrintable(QStringLiteral("Auth::stop() took %1 ms").arg(elapsedMs)));

        for (const QList<QVariant> &err : std::as_const(errorSpy)) {
            QVERIFY2(err.at(1).value<Auth::Error>() != Auth::ERROR_INTERNAL,
                     qPrintable(QStringLiteral("Unexpected ERROR_INTERNAL: %1").arg(err.at(0).toString())));
        }
    }
};

QTEST_MAIN(BiometricAuthTest)
#include "biometricauthtest.moc"
