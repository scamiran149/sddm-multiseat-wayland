/***************************************************************************
* Copyright (c) 2014-2015 Pier Luigi Fiorini <pierluigi.fiorini@gmail.com>
* Copyright (c) 2014 Martin Bříza <mbriza@redhat.com>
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

#ifndef SDDM_DISPLAY_H
#define SDDM_DISPLAY_H

#include <QObject>
#include <QPointer>
#include <QDir>

#include "Auth.h"
#include "Session.h"

class QLocalSocket;

namespace SDDM {
    class Authenticator;
    class DisplayServer;
    class Seat;
    class SocketServer;
    class Greeter;

    class Display : public QObject {
        Q_OBJECT
        Q_DISABLE_COPY(Display)
    public:
        enum DisplayServerType {
            X11DisplayServerType,
            X11UserDisplayServerType,
            WaylandDisplayServerType
        };
        Q_ENUM(DisplayServerType)

        static DisplayServerType defaultDisplayServerType();
        explicit Display(Seat *parent, DisplayServerType serverType);
        ~Display();

        DisplayServerType displayServerType() const;
        DisplayServer *displayServer() const;

        int terminalId() const;

        const QString &name() const;

        QString sessionType() const;
        QString reuseSessionId() const { return m_reuseSessionId; }

        Seat *seat() const;

    public slots:
        bool start();
        void stop();

        void login(QLocalSocket *socket,
                   const QString &user, const QString &password,
                   const Session &session);
        void startBiometric(QLocalSocket *socket,
                            const QString &user, const Session &session);
        void stopBiometric(QLocalSocket *socket);
        void displayServerStarted();

    signals:
        void stopped();
        void displayServerFailed();

        void loginFailed(QLocalSocket *socket);
        void loginSucceeded(QLocalSocket *socket);

    private:
        QString findGreeterTheme() const;
        bool findSessionEntry(const QStringList &dirPaths, const QString &name) const;

        bool startAuth(const QString &user, const QString &password,
                       const Session &session);
        bool isBiometricSeatAllowed() const;
        bool isBiometricAvailableForUser(const QString &user) const;
        QString findReuseSessionId(const QString &user) const;
        void prepareSessionLaunch(Auth *auth, const Session &session);
        void saveLastUserAndSession(const QString &user);

        void startSocketServerAndGreeter();
        bool handleAutologinFailure();

        DisplayServerType m_displayServerType = X11DisplayServerType;

        bool m_started { false };
        bool m_sessionEstablished { false };
        bool m_biometricActiveSession { false };
        bool m_biometricStopping { false };

        int m_terminalId = -1;
        int m_sessionTerminalId = 0;

        QString m_passPhrase;
        QString m_sessionName;
        QString m_reuseSessionId;
        QString m_biometricReuseSessionId;

        Session m_autologinSession;
        Session m_biometricSession;

        Auth *m_auth { nullptr };
        Auth *m_biometricAuth { nullptr };
        DisplayServer *m_displayServer { nullptr };
        Seat *m_seat { nullptr };
        SocketServer *m_socketServer { nullptr };
        QPointer<QLocalSocket> m_socket;
        QPointer<QLocalSocket> m_greeterSocket;
        Greeter *m_greeter { nullptr };

    private slots:
        void slotGreeterConnected(QLocalSocket *socket);
        void slotRequestChanged();
        void slotAuthenticationFinished(const QString &user, bool success);
        void slotSessionStarted(bool success);
        void slotHelperFinished(Auth::HelperExitStatus status);
        void slotAuthInfo(const QString &message, Auth::Info info);
        void slotAuthError(const QString &message, Auth::Error error);

        void slotBiometricRequestChanged();
        void slotBiometricAuthenticationFinished(const QString &user, bool success);
        void slotBiometricSessionStarted(bool success);
        void slotBiometricHelperFinished(Auth::HelperExitStatus status);
        void slotBiometricAuthInfo(const QString &message, Auth::Info info);
        void slotBiometricAuthError(const QString &message, Auth::Error error);
    };
}

#endif // SDDM_DISPLAY_H
