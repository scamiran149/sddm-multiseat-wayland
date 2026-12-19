/***************************************************************************
* Copyright (c) 2015 Pier Luigi Fiorini <pierluigi.fiorini@gmail.com>
* Copyright (c) 2013 Abdurrahman AVCI <abdurrahmanavci@gmail.com>
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program; if not, write to the
* Free Software Foundation, Inc.,
* 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
***************************************************************************/

#include "GreeterProxy.h"

#include "Configuration.h"
#include "Messages.h"
#include "SessionModel.h"
#include "SocketWriter.h"

#include <QLocalSocket>

namespace SDDM {
    class GreeterProxyPrivate {
    public:
        SessionModel *sessionModel { nullptr };
        QLocalSocket *socket { nullptr };
        QString hostName;
        bool canPowerOff { false };
        bool canReboot { false };
        bool canSuspend { false };
        bool canHibernate { false };
        bool canHybridSleep { false };
        bool biometricAvailable { false };
        bool biometricAvailabilityKnown { false };
        int biometricState { BiometricIdle };
        bool testMode { false };
        bool biometricIdlePaused { false };
        bool biometricStopSentOnIdle { false };
        bool hasBiometricTarget { false };
        QString biometricUser;
        int biometricSessionIndex { -1 };
        bool pendingBiometricStart { false };
        QString pendingBiometricUser;
        int pendingBiometricSessionIndex { -1 };
    };

    GreeterProxy::GreeterProxy(const QString &socket, QObject *parent) : QObject(parent), d(new GreeterProxyPrivate()) {
        d->socket = new QLocalSocket(this);
        // connect signals
        connect(d->socket, &QLocalSocket::connected, this, &GreeterProxy::connected);
        connect(d->socket, &QLocalSocket::disconnected, this, &GreeterProxy::disconnected);
        connect(d->socket, &QLocalSocket::readyRead, this, &GreeterProxy::readyRead);
        connect(d->socket, &QLocalSocket::errorOccurred, this, &GreeterProxy::error);

        // connect to server
        d->socket->connectToServer(socket);
    }

    GreeterProxy::~GreeterProxy() {
        delete d;
    }

    const QString &GreeterProxy::hostName() const {
        return d->hostName;
    }

    void GreeterProxy::setSessionModel(SessionModel *model) {
        d->sessionModel = model;
    }

    bool GreeterProxy::canPowerOff() const {
        return d->canPowerOff;
    }

    bool GreeterProxy::canReboot() const {
        return d->canReboot;
    }

    bool GreeterProxy::canSuspend() const {
        return d->canSuspend;
    }

    bool GreeterProxy::canHibernate() const {
        return d->canHibernate;
    }

    bool GreeterProxy::canHybridSleep() const {
        return d->canHybridSleep;
    }

    bool GreeterProxy::biometricAvailable() const {
        return d->biometricAvailable;
    }

    int GreeterProxy::biometricState() const {
        return d->biometricState;
    }

    void GreeterProxy::setTestMode(bool testing) {
        d->testMode = testing;
    }

    void GreeterProxy::simulateBiometricEvent(const QString &kind, const QString &message) {
        if (!d->testMode)
            return;

        if (kind == QLatin1String("listening")) {
            if (!d->biometricAvailable) {
                d->biometricAvailable = true;
                emit biometricAvailableChanged(true);
            }
            if (d->biometricState != BiometricRunning) {
                d->biometricState = BiometricRunning;
                emit biometricStateChanged(d->biometricState);
            }
        } else if (kind == QLatin1String("info")) {
            emit biometricInfoMessage(message);
        } else if (kind == QLatin1String("error")) {
            emit biometricErrorMessage(message);
        } else if (kind == QLatin1String("timeout")) {
            if (d->biometricState != BiometricPaused) {
                d->biometricState = BiometricPaused;
                emit biometricStateChanged(d->biometricState);
            }
            if (!message.isEmpty())
                emit biometricInfoMessage(message);
        } else if (kind == QLatin1String("success")) {
            if (d->biometricState != BiometricAuthenticated) {
                d->biometricState = BiometricAuthenticated;
                emit biometricStateChanged(d->biometricState);
            }
        } else {
            qWarning() << "Unknown simulated biometric event:" << kind;
        }
    }

    bool GreeterProxy::isConnected() const {
        return d->socket->state() == QLocalSocket::ConnectedState;
    }

    void GreeterProxy::powerOff() {
        SocketWriter(d->socket) << quint32(GreeterMessages::PowerOff);
    }

    void GreeterProxy::reboot() {
        SocketWriter(d->socket) << quint32(GreeterMessages::Reboot);
    }

    void GreeterProxy::suspend() {
        SocketWriter(d->socket) << quint32(GreeterMessages::Suspend);
    }

    void GreeterProxy::hibernate() {
        SocketWriter(d->socket) << quint32(GreeterMessages::Hibernate);
    }

    void GreeterProxy::hybridSleep() {
        SocketWriter(d->socket) << quint32(GreeterMessages::HybridSleep);
    }

    void GreeterProxy::login(const QString &user, const QString &password, const int sessionIndex) const {
        if (!d->sessionModel) {
            // log error
            qCritical() << "Session model is not set.";

            // return
            return;
        }

        // get model index
        QModelIndex index = d->sessionModel->index(sessionIndex, 0);

        // send command to the daemon
        Session::Type type = static_cast<Session::Type>(d->sessionModel->data(index, SessionModel::TypeRole).toInt());
        QString name = d->sessionModel->data(index, SessionModel::FileRole).toString();
        Session session(type, name);
        SocketWriter(d->socket) << quint32(GreeterMessages::Login) << user << password << session;
    }

    void GreeterProxy::startBiometric(const QString &user, int sessionIndex) {
        if (user.isEmpty() || user == QLatin1String("sddm") || sessionIndex < 0)
            return;

        d->hasBiometricTarget = true;
        d->biometricUser = user;
        d->biometricSessionIndex = sessionIndex;

        if (d->testMode)
            return;

        if (!d->biometricAvailabilityKnown) {
            d->pendingBiometricStart = true;
            d->pendingBiometricUser = user;
            d->pendingBiometricSessionIndex = sessionIndex;
            return;
        }

        if (!d->biometricAvailable || d->biometricIdlePaused)
            return;

        if (!d->sessionModel) {
            qCritical() << "Session model is not set.";
            return;
        }

        if (!d->biometricStopSentOnIdle && d->biometricState == BiometricRunning && d->pendingBiometricUser == user && d->pendingBiometricSessionIndex == sessionIndex)
            return;

        if (d->socket->state() != QLocalSocket::ConnectedState)
            return;

        const QModelIndex index = d->sessionModel->index(sessionIndex, 0);
        if (!index.isValid())
            return;

        d->pendingBiometricStart = false;
        d->biometricStopSentOnIdle = false;
        d->pendingBiometricUser = user;
        d->pendingBiometricSessionIndex = sessionIndex;

        const Session::Type type = static_cast<Session::Type>(d->sessionModel->data(index, SessionModel::TypeRole).toInt());
        const QString name = d->sessionModel->data(index, SessionModel::FileRole).toString();
        Session session(type, name);
        SocketWriter(d->socket) << quint32(GreeterMessages::StartBiometric) << user << session;
    }

    void GreeterProxy::stopBiometric() {
        d->pendingBiometricStart = false;
        d->biometricStopSentOnIdle = false;
        d->hasBiometricTarget = false;
        d->biometricUser.clear();
        d->biometricSessionIndex = -1;
        d->pendingBiometricUser.clear();
        d->pendingBiometricSessionIndex = -1;

        if (!d->testMode && d->socket->state() == QLocalSocket::ConnectedState)
            SocketWriter(d->socket) << quint32(GreeterMessages::StopBiometric);
    }

    void GreeterProxy::pauseBiometricForIdle() {
        d->biometricIdlePaused = true;
        if (!d->testMode && d->hasBiometricTarget && d->biometricAvailable
            && d->socket->state() == QLocalSocket::ConnectedState) {
            d->biometricStopSentOnIdle = true;
            SocketWriter(d->socket) << quint32(GreeterMessages::StopBiometric);
        }
    }

    void GreeterProxy::resumeBiometricFromIdle() {
        if (!d->biometricIdlePaused)
            return;
        d->biometricIdlePaused = false;
        if (d->hasBiometricTarget && d->biometricAvailable && d->biometricState != BiometricAuthenticated)
            startBiometric(d->biometricUser, d->biometricSessionIndex);
    }

    void GreeterProxy::connected() {
        // log connection
        qDebug() << "Connected to the daemon.";

        // send connected message
        SocketWriter(d->socket) << quint32(GreeterMessages::Connect);
    }

    void GreeterProxy::disconnected() {
        // log disconnection
        qDebug() << "Disconnected from the daemon.";

        Q_EMIT socketDisconnected();
    }

    void GreeterProxy::error() {
        qCritical() << "Socket error: " << d->socket->errorString();
    }

    void GreeterProxy::readyRead() {
        // input stream
        QDataStream input(d->socket);

        while (input.device()->bytesAvailable()) {
            // read message
            quint32 message;
            input >> message;

            switch (DaemonMessages(message)) {
                case DaemonMessages::Capabilities: {
                    // log message
                    qDebug() << "Message received from daemon: Capabilities";

                    // read capabilities
                    quint32 capabilities;
                    input >> capabilities;

                    // parse capabilities
                    d->canPowerOff = capabilities & Capability::PowerOff;
                    d->canReboot = capabilities & Capability::Reboot;
                    d->canSuspend = capabilities & Capability::Suspend;
                    d->canHibernate = capabilities & Capability::Hibernate;
                    d->canHybridSleep = capabilities & Capability::HybridSleep;

                    // emit signals
                    emit canPowerOffChanged(d->canPowerOff);
                    emit canRebootChanged(d->canReboot);
                    emit canSuspendChanged(d->canSuspend);
                    emit canHibernateChanged(d->canHibernate);
                    emit canHybridSleepChanged(d->canHybridSleep);
                }
                break;
                case DaemonMessages::HostName: {
                    // log message
                    qDebug() << "Message received from daemon: HostName";

                    // read host name
                    input >> d->hostName;

                    // emit signal
                    emit hostNameChanged(d->hostName);
                }
                break;
                case DaemonMessages::LoginSucceeded: {
                    // log message
                    qDebug() << "Message received from daemon: LoginSucceeded";

                    // emit signal
                    emit loginSucceeded();
                }
                break;
                case DaemonMessages::LoginFailed: {
                    // log message
                    qDebug() << "Message received from daemon: LoginFailed";

                    // emit signal
                    emit loginFailed();
                }
                break;
                case DaemonMessages::InformationMessage: {
                    QString message;
                    input >> message;

                    qDebug() << "Information Message received from daemon: " << message;
                    emit informationMessage(message);
                }
                break;
                case DaemonMessages::BiometricAvailable: {
                    quint32 available = 0;
                    input >> available;
                    const bool isAvailable = (available != 0);
                    const bool changed = (d->biometricAvailable != isAvailable);
                    d->biometricAvailable = isAvailable;
                    d->biometricAvailabilityKnown = true;
                    if (changed)
                        emit biometricAvailableChanged(d->biometricAvailable);
                    if (d->pendingBiometricStart) {
                        const QString user = d->pendingBiometricUser;
                        const int sessionIndex = d->pendingBiometricSessionIndex;
                        d->pendingBiometricStart = false;
                        if (d->biometricAvailable && !d->biometricIdlePaused)
                            startBiometric(user, sessionIndex);
                    }
                }
                break;
                case DaemonMessages::BiometricStateChanged: {
                    quint32 state = 0;
                    input >> state;
                    if (state != BiometricRunning)
                        d->biometricStopSentOnIdle = false;
                    if (d->biometricState != static_cast<int>(state)) {
                        d->biometricState = static_cast<int>(state);
                        emit biometricStateChanged(d->biometricState);
                    }
                }
                break;
                case DaemonMessages::BiometricInfoMessage: {
                    QString message;
                    input >> message;
                    emit biometricInfoMessage(message);
                }
                break;
                case DaemonMessages::BiometricErrorMessage: {
                    QString message;
                    input >> message;
                    emit biometricErrorMessage(message);
                }
                break;
                default: {
                    // log message
                    qWarning() << "Unknown message received from daemon.";
                }
            }
        }
    }
}
