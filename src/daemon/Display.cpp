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

#include "Display.h"

#include "Configuration.h"
#include "DaemonApp.h"
#include "DisplayManager.h"
#include "XorgDisplayServer.h"
#include "XorgUserDisplayServer.h"
#include "Seat.h"
#include "SocketServer.h"
#include "Greeter.h"
#include "Messages.h"
#include "Utils.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTextStream>
#include <QTimer>
#include <QLocalSocket>

#include <pwd.h>
#include <unistd.h>
#include <sys/time.h>

#include <sys/ioctl.h>
#include <fcntl.h>

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusReply>

#include "Login1Manager.h"
#include "Login1Session.h"
#include "VirtualTerminal.h"
#include "WaylandDisplayServer.h"
#include "config.h"

static int s_ttyFailures = 0;
#define STRINGIFY(x) #x

namespace SDDM {
    bool isTtyInUse(const QString &desiredTty) {
        if (Logind::isAvailable()) {
            OrgFreedesktopLogin1ManagerInterface manager(Logind::serviceName(), Logind::managerPath(), QDBusConnection::systemBus());
            auto reply = manager.ListSessions();
            reply.waitForFinished();

            const auto info = reply.value();
            for(const SessionInfo &s : info) {
                OrgFreedesktopLogin1SessionInterface session(Logind::serviceName(), s.sessionPath.path(), QDBusConnection::systemBus());
                if (desiredTty == session.tTY() && session.state() != QLatin1String("closing")) {
                    qDebug() << "tty" << desiredTty << "already in use by" << session.user().path.path() << session.state()
                                      << session.display() << session.desktop() << session.vTNr();
                    return true;
                }
            }
        }
        return false;
    }

    int fetchAvailableVt() {
        if (!isTtyInUse(QStringLiteral("tty" STRINGIFY(SDDM_INITIAL_VT)))) {
            return SDDM_INITIAL_VT;
        }
        const auto vt = VirtualTerminal::currentVt();
        if (vt > 0 && !isTtyInUse(QStringLiteral("tty%1").arg(vt))) {
            return vt;
        }
        return VirtualTerminal::setUpNewVt();
    }

    QString findPamServiceFile(const QString &service) {
        if (service.isEmpty() || service.contains(QLatin1Char('/')) || service.contains(QStringLiteral("..")))
            return QString();
        const QStringList dirs = {
            QStringLiteral("/etc/pam.d"),
            QStringLiteral("/usr/lib/pam.d")
        };
        for (const QString &dir : dirs) {
            const QString path = QStringLiteral("%1/%2").arg(dir, service);
            const QFileInfo info(path);
            if (info.exists() && info.isFile())
                return path;
        }
        return QString();
    }

    Display::DisplayServerType Display::defaultDisplayServerType()
    {
        const QString &displayServerType = mainConfig.DisplayServer.get().toLower();
        DisplayServerType ret;
        if (displayServerType == QStringLiteral("x11-user")) {
            ret = X11UserDisplayServerType;
        } else if (displayServerType == QStringLiteral("wayland")) {
            ret = WaylandDisplayServerType;
        } else {
            if (displayServerType != QLatin1String("x11")) {
                qWarning("\"%s\" is an invalid value for General.DisplayServer: fall back to \"x11\"",
                    qPrintable(displayServerType));
            }
            ret = X11DisplayServerType;
        }
        return ret;
    }

    Display::Display(Seat *parent, DisplayServerType serverType)
        : QObject(parent),
        m_displayServerType(serverType),
        m_auth(new Auth(this)),
        m_biometricAuth(new Auth(this)),
        m_seat(parent),
        m_socketServer(new SocketServer(this)),
        m_greeter(new Greeter(this))
    {
        // Create display server
        switch (m_displayServerType) {
        case X11DisplayServerType:
            if (seat()->canTTY()) {
                m_terminalId = VirtualTerminal::setUpNewVt();
            }
            m_displayServer = new XorgDisplayServer(this);
            break;
        case X11UserDisplayServerType:
            if (seat()->canTTY()) {
                m_terminalId = fetchAvailableVt();
            }
            m_displayServer = new XorgUserDisplayServer(this);
            m_greeter->setDisplayServerCommand(XorgUserDisplayServer::command(this));
            break;
        case WaylandDisplayServerType:
            if (seat()->canTTY()) {
                m_terminalId = fetchAvailableVt();
            }
            m_displayServer = new WaylandDisplayServer(this);
            m_greeter->setDisplayServerCommand(mainConfig.Wayland.CompositorCommand.get());
            break;
        }

        qDebug("Using VT %d", m_terminalId);

        // respond to authentication requests
        m_auth->setVerbose(true);
        connect(m_auth, &Auth::requestChanged, this, &Display::slotRequestChanged);
        connect(m_auth, &Auth::authentication, this, &Display::slotAuthenticationFinished);
        connect(m_auth, &Auth::sessionStarted, this, &Display::slotSessionStarted);
        connect(m_auth, &Auth::finished, this, &Display::slotHelperFinished);
        connect(m_auth, &Auth::info, this, &Display::slotAuthInfo);
        connect(m_auth, &Auth::error, this, &Display::slotAuthError);

        // respond to parallel biometric authentication requests
        m_biometricAuth->setVerbose(true);
        connect(m_biometricAuth, &Auth::requestChanged, this, &Display::slotBiometricRequestChanged);
        connect(m_biometricAuth, &Auth::authentication, this, &Display::slotBiometricAuthenticationFinished);
        connect(m_biometricAuth, &Auth::sessionStarted, this, &Display::slotBiometricSessionStarted);
        connect(m_biometricAuth, &Auth::finished, this, &Display::slotBiometricHelperFinished);
        connect(m_biometricAuth, &Auth::info, this, &Display::slotBiometricAuthInfo);
        connect(m_biometricAuth, &Auth::error, this, &Display::slotBiometricAuthError);

        // restart display after display server ended
        connect(m_displayServer, &DisplayServer::started, this, &Display::displayServerStarted);
        connect(m_displayServer, &DisplayServer::stopped, this, &Display::stop);

        // connect login and biometric signals
        connect(m_socketServer, &SocketServer::greeterConnected, this, &Display::slotGreeterConnected);
        connect(m_socketServer, &SocketServer::login, this, &Display::login);
        connect(m_socketServer, &SocketServer::startBiometric, this, &Display::startBiometric);
        connect(m_socketServer, &SocketServer::stopBiometric, this, &Display::stopBiometric);

        // connect login result signals
        connect(this, &Display::loginFailed, m_socketServer, &SocketServer::loginFailed);
        connect(this, &Display::loginSucceeded, m_socketServer, &SocketServer::loginSucceeded);

        connect(m_greeter, &Greeter::failed, this, &Display::stop);
        connect(m_greeter, &Greeter::ttyFailed, this, [this] {
            ++s_ttyFailures;
            if (s_ttyFailures > 5) {
                QCoreApplication::exit(23);
            }
            // It might be the case that we are trying a tty that has been taken over by a
            // different process. In such a case, switch back to the initial one and try again.
            VirtualTerminal::jumpToVt(SDDM_INITIAL_VT, true);
            stop();
        });
        connect(m_greeter, &Greeter::displayServerFailed, this, &Display::displayServerFailed);

        // Load autologin configuration (whether to autologin, user, session, session type)
        if ((daemonApp->first || mainConfig.Autologin.Relogin.get()) &&
            !mainConfig.Autologin.User.get().isEmpty()) {
            // determine session type
            QString autologinSession = mainConfig.Autologin.Session.get();
            // not configured: try last successful logged in
            if (autologinSession.isEmpty()) {
                autologinSession = stateConfig.Last.Session.get();
            }
            if (findSessionEntry(mainConfig.Wayland.SessionDir.get(), autologinSession)) {
                m_autologinSession.setTo(Session::WaylandSession, autologinSession);
            } else if (findSessionEntry(mainConfig.X11.SessionDir.get(), autologinSession)) {
                m_autologinSession.setTo(Session::X11Session, autologinSession);
            } else {
                qCritical() << "Unable to find autologin session entry" << autologinSession;
            }
        }

        // reset first flag
        daemonApp->first = false;
    }

    Display::~Display() {
        disconnect(m_auth, &Auth::finished, this, &Display::slotHelperFinished);
        disconnect(m_biometricAuth, &Auth::finished, this, &Display::slotBiometricHelperFinished);
        stop();
    }

    Display::DisplayServerType Display::displayServerType() const
    {
        return m_displayServerType;
    }

    DisplayServer *Display::displayServer() const
    {
        return m_displayServer;
    }

    int Display::terminalId() const {
        return (m_auth->isActive() || m_biometricActiveSession) ? m_sessionTerminalId : m_terminalId;
    }

    const QString &Display::name() const {
        return m_displayServer->display();
    }

    QString Display::sessionType() const {
        return m_displayServer->sessionType();
    }

    Seat *Display::seat() const {
        return m_seat;
    }

    bool Display::start() {
        if (m_started)
            return true;

        m_started = true;

        // Handle autologin early, unless it needs the display server to be up
        // (rootful X + X11 autologin session).
        if (m_autologinSession.isValid()
            && !(m_displayServerType == X11DisplayServerType
                 && m_autologinSession.type() == Session::X11Session)) {
            m_auth->setAutologin(true);
            if (startAuth(mainConfig.Autologin.User.get(), QString(), m_autologinSession))
                return true;
            else
                return handleAutologinFailure();
         }

        return m_displayServer->start();
    }

    void Display::startSocketServerAndGreeter() {
        // start socket server
        m_socketServer->start(m_displayServer->display());

        if (!daemonApp->testing()) {
            // change the owner and group of the socket to avoid permission denied errors
            struct passwd *pw = getpwnam("sddm");
            if (pw) {
                if (chown(qPrintable(m_socketServer->socketAddress()), pw->pw_uid, pw->pw_gid) == -1) {
                    qWarning() << "Failed to change owner of the socket";
                    return;
                }
            }
        }

        m_greeter->setSocket(m_socketServer->socketAddress());
        m_greeter->setTheme(findGreeterTheme());

        // start greeter
        m_greeter->start();
    }

    bool Display::handleAutologinFailure() {
        qWarning() << "Autologin failed!";
        m_auth->setAutologin(false);
        // For late autologin handling only the greeter needs to be started.
        if (m_displayServerType == X11DisplayServerType
            && m_autologinSession.type() == Session::X11Session) {
            startSocketServerAndGreeter();
            return true;
        } else {
            return m_displayServer->start();
        }
    }

    void Display::displayServerStarted() {
        // setup display
        m_displayServer->setupDisplay();

        // log message
        qDebug() << "Display server started.";

        // Handle autologin late if it needs the display server to be up
        // (rootful X + X11 autologin session).
        if (m_autologinSession.isValid()
            && (m_displayServerType == X11DisplayServerType
                && m_autologinSession.type() == Session::X11Session)) {
            m_auth->setAutologin(true);
            if (!startAuth(mainConfig.Autologin.User.get(), QString(), m_autologinSession))
                handleAutologinFailure();

            return;
        }

        startSocketServerAndGreeter();
    }

    void Display::stop() {
        // check flag
        if (!m_started)
            return;

        // stop the greeter
        m_greeter->stop();

        m_auth->stop();

        m_biometricStopping = true;
        m_biometricActiveSession = false;
        m_biometricAuth->stop();
        m_biometricStopping = false;

        // stop socket server
        m_socketServer->stop();

        // stop display server
        m_displayServer->blockSignals(true);
        m_displayServer->stop();
        m_displayServer->blockSignals(false);

        // reset flags
        m_started = false;
        m_sessionEstablished = false;

        // emit signal
        emit stopped();
    }

    void Display::login(QLocalSocket *socket,
                        const QString &user, const QString &password,
                        const Session &session) {
        if (m_sessionEstablished)
            return;

        m_socket = socket;

        //the SDDM user has special privileges that skip password checking so that we can load the greeter
        //block ever trying to log in as the SDDM user
        if (user == QLatin1String("sddm")) {
            emit loginFailed(m_socket);
            return;
        }

        // authenticate
        startAuth(user, password, session);
    }

    bool Display::isBiometricSeatAllowed() const {
        if (!mainConfig.Biometric.EnableFingerprint.get())
            return false;
        const QString pamService = mainConfig.Biometric.PamService.get();
        if (pamService.isEmpty())
            return false;
        if (!mainConfig.Biometric.AllowedSeats.get().contains(seat()->name()))
            return false;
        return !findPamServiceFile(pamService).isEmpty();
    }

    bool Display::isBiometricAvailableForUser(const QString &user) const {
        if (user.isEmpty() || user == QLatin1String("sddm"))
            return false;
        if (!isBiometricSeatAllowed())
            return false;

        const QString pamPath = findPamServiceFile(mainConfig.Biometric.PamService.get());
        QFile pamFile(pamPath);
        if (!pamFile.open(QIODevice::ReadOnly | QIODevice::Text))
            return false;

        bool hasAuthLine = false;
        bool usesFprintd = false;
        QTextStream in(&pamFile);
        const QRegularExpression whitespace(QStringLiteral("\\s+"));
        while (!in.atEnd()) {
            const QString line = in.readLine().trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
                continue;
            const QStringList parts = line.split(whitespace, Qt::SkipEmptyParts);
            if (parts.size() < 3)
                continue;
            const QString type = parts[0];
            if (type != QLatin1String("auth") && type != QLatin1String("-auth"))
                continue;
            hasAuthLine = true;
            for (int i = 1; i < parts.size(); ++i) {
                if (parts[i].startsWith(QLatin1Char('#')))
                    break;
                if (parts[i].contains(QStringLiteral("pam_fprintd.so"))) {
                    usesFprintd = true;
                    break;
                }
            }
            if (usesFprintd)
                break;
        }

        if (!hasAuthLine)
            return false;
        if (!usesFprintd)
            return true;

        QDBusConnection bus = QDBusConnection::systemBus();
        if (!bus.isConnected())
            return false;

        const QDBusMessage getDeviceMsg = QDBusMessage::createMethodCall(
            QStringLiteral("net.reactivated.Fprint"),
            QStringLiteral("/net/reactivated/Fprint/Manager"),
            QStringLiteral("net.reactivated.Fprint.Manager"),
            QStringLiteral("GetDefaultDevice"));
        const QDBusReply<QDBusObjectPath> deviceReply(bus.call(getDeviceMsg, QDBus::Block, 1500));
        if (!deviceReply.isValid() || deviceReply.value().path().isEmpty())
            return false;

        QDBusMessage listMsg = QDBusMessage::createMethodCall(
            QStringLiteral("net.reactivated.Fprint"),
            deviceReply.value().path(),
            QStringLiteral("net.reactivated.Fprint.Device"),
            QStringLiteral("ListEnrolledFingers"));
        listMsg << user;
        const QDBusReply<QStringList> listReply(bus.call(listMsg, QDBus::Block, 1500));
        if (!listReply.isValid())
            return false;

        return !listReply.value().isEmpty();
    }

    void Display::slotGreeterConnected(QLocalSocket *socket) {
        m_greeterSocket = socket;
        m_socketServer->biometricAvailable(socket, isBiometricSeatAllowed());
    }

    void Display::startBiometric(QLocalSocket *socket, const QString &user, const Session &session) {
        m_greeterSocket = socket;

        if (m_sessionEstablished || m_biometricActiveSession)
            return;

        if (user.isEmpty() || user == QLatin1String("sddm")
            || !session.isValid() || session.xdgSessionType().isEmpty() || session.exec().isEmpty()
            || !isBiometricAvailableForUser(user)) {
            stopBiometric(socket);
            return;
        }

        if (m_biometricAuth->isActive()) {
            m_biometricStopping = true;
            m_biometricAuth->stop();
        }
        m_biometricStopping = false;

        m_biometricSession = session;
        m_biometricReuseSessionId = findReuseSessionId(user);

        m_biometricAuth->clearEnvironment();
        m_biometricAuth->setService(mainConfig.Biometric.PamService.get());
        m_biometricAuth->setUser(user);
        m_biometricAuth->setSession(m_biometricReuseSessionId.isNull() ? session.exec() : QString());
        if (session.xdgSessionType() == QLatin1String("x11") && m_displayServerType != X11DisplayServerType) {
            m_biometricAuth->setDisplayServerCommand(XorgUserDisplayServer::command(this));
        } else {
            m_biometricAuth->setDisplayServerCommand(QString());
        }
        m_biometricAuth->start();

        if (m_greeterSocket)
            m_socketServer->biometricStateChanged(m_greeterSocket, BiometricRunning);
    }

    void Display::stopBiometric(QLocalSocket *socket) {
        Q_UNUSED(socket);
        if (m_biometricActiveSession)
            return;

        m_biometricStopping = true;
        m_biometricAuth->stop();
        m_biometricStopping = false;

        if (m_greeterSocket)
            m_socketServer->biometricStateChanged(m_greeterSocket, BiometricIdle);
    }

    QString Display::findGreeterTheme() const {
        QString themeName = mainConfig.Theme.Current.get();

        // an unconfigured theme means the user wants to load the
        // default theme from the resources
        if (themeName.isEmpty())
            return QString();

        QDir dir(mainConfig.Theme.ThemeDir.get());

        // return the default theme if it exists
        if (dir.exists(themeName))
            return dir.absoluteFilePath(themeName);

        // otherwise use the embedded theme
        qWarning() << "The configured theme" << themeName << "doesn't exist, using the embedded theme instead";
        return QString();
    }

    bool Display::findSessionEntry(const QStringList &dirPaths, const QString &name) const {
        const QFileInfo fileInfo(name);
        QString fileName = name;

        // append extension
        const QString extension = QStringLiteral(".desktop");
        if (!fileName.endsWith(extension))
            fileName += extension;

        for (const auto &path: dirPaths) {
            QDir dir = path;

            // Given an absolute path: Check that it matches dir
            if (fileInfo.isAbsolute() && fileInfo.absolutePath() != dir.absolutePath())
                continue;

            if (dir.exists(fileName))
                return true;
        }
        return false;
    }

    QString Display::findReuseSessionId(const QString &user) const {
        if (Logind::isAvailable() && mainConfig.Users.ReuseSession.get()) {
            OrgFreedesktopLogin1ManagerInterface manager(Logind::serviceName(), Logind::managerPath(), QDBusConnection::systemBus());
            auto reply = manager.ListSessions();
            reply.waitForFinished();

            const QString biometricService = mainConfig.Biometric.PamService.get();
            const auto info = reply.value();
            for (const SessionInfo &s : info) {
                if (s.userName == user) {
                    OrgFreedesktopLogin1SessionInterface session(Logind::serviceName(), s.sessionPath.path(), QDBusConnection::systemBus());
                    const QString service = session.service();
                    if ((service == QLatin1String("sddm") || (!biometricService.isEmpty() && service == biometricService))
                        && session.state() == QLatin1String("online")) {
                        return s.sessionId;
                    }
                }
            }
        }
        return QString();
    }

    void Display::prepareSessionLaunch(Auth *auth, const Session &session) {
        // save session desktop file name, we'll use it to set the
        // last session later, in slotAuthenticationFinished() / slotBiometricAuthenticationFinished()
        m_sessionName = session.fileName();

        m_sessionTerminalId = m_terminalId;
        if ((session.type() == Session::WaylandSession && m_displayServerType == X11DisplayServerType) || (m_greeter->isRunning() && m_displayServerType != X11DisplayServerType)) {
            // Create a new VT when we need to have another compositor running
            if (seat()->canTTY()) {
                m_sessionTerminalId = VirtualTerminal::setUpNewVt();
            }
        }

        // some information
        qDebug() << "Session" << m_sessionName << "selected, command:" << session.exec() << "for VT" << m_sessionTerminalId;

        QProcessEnvironment env;
        env.insert(session.additionalEnv());

        env.insert(QStringLiteral("PATH"), mainConfig.Users.DefaultPath.get());
        env.insert(QStringLiteral("XDG_SEAT_PATH"), daemonApp->displayManager()->seatPath(seat()->name()));
        env.insert(QStringLiteral("XDG_SESSION_PATH"), daemonApp->displayManager()->sessionPath(QStringLiteral("Session%1").arg(daemonApp->newSessionId())));
        env.insert(QStringLiteral("DESKTOP_SESSION"), session.desktopSession());
        if (!session.desktopNames().isEmpty())
            env.insert(QStringLiteral("XDG_CURRENT_DESKTOP"), session.desktopNames());
        env.insert(QStringLiteral("XDG_SESSION_CLASS"), QStringLiteral("user"));
        env.insert(QStringLiteral("XDG_SESSION_TYPE"), session.xdgSessionType());
        env.insert(QStringLiteral("XDG_SEAT"), seat()->name());
        if (m_sessionTerminalId > 0)
            env.insert(QStringLiteral("XDG_VTNR"), QString::number(m_sessionTerminalId));
#ifdef HAVE_SYSTEMD
        env.insert(QStringLiteral("XDG_SESSION_DESKTOP"), session.desktopNames());
#endif

        if (session.xdgSessionType() == QLatin1String("x11")) {
            if (m_displayServerType == X11DisplayServerType)
                env.insert(QStringLiteral("DISPLAY"), name());
            else
                auth->setDisplayServerCommand(XorgUserDisplayServer::command(this));
        } else {
            auth->setDisplayServerCommand(QStringLiteral());
        }
        auth->insertEnvironment(env);
    }

    void Display::saveLastUserAndSession(const QString &user) {
        if (mainConfig.Users.RememberLastUser.get())
            stateConfig.Last.User.set(user);
        else
            stateConfig.Last.User.setDefault();
        if (mainConfig.Users.RememberLastSession.get())
            stateConfig.Last.Session.set(m_sessionName);
        else
            stateConfig.Last.Session.setDefault();
        stateConfig.save();
    }

    bool Display::startAuth(const QString &user, const QString &password, const Session &session) {

        if (m_sessionEstablished) {
            return false;
        }

        if (m_auth->isActive()) {
            qWarning() << "Existing authentication ongoing, aborting";
            return false;
        }

        m_passPhrase = password;

        // sanity check
        if (!session.isValid()) {
            qCritical() << "Invalid session" << session.fileName();
            return false;
        }
        if (session.xdgSessionType().isEmpty()) {
            qCritical() << "Failed to find XDG session type for session" << session.fileName();
            return false;
        }
        if (session.exec().isEmpty()) {
            qCritical() << "Failed to find command for session" << session.fileName();
            return false;
        }

        m_reuseSessionId = findReuseSessionId(user);

        m_auth->clearEnvironment();
        prepareSessionLaunch(m_auth, session);
        m_auth->setUser(user);
        m_auth->setSession(m_reuseSessionId.isNull() ? session.exec() : QString());
        m_auth->start();

        return true;
    }

    void Display::slotAuthenticationFinished(const QString &user, bool success) {
        if (m_auth->autologin() && !success) {
            handleAutologinFailure();
            return;
        }

        if (success) {
            if (m_sessionEstablished) {
                m_auth->stop();
                m_socket = nullptr;
                return;
            }
            m_sessionEstablished = true;
            m_biometricStopping = true;
            m_biometricAuth->stop();
            m_biometricStopping = false;
            if (m_greeterSocket)
                m_socketServer->biometricStateChanged(m_greeterSocket, BiometricIdle);

            qDebug() << "Authentication for user " << user << " successful";

            if (!m_reuseSessionId.isNull()) {
                OrgFreedesktopLogin1ManagerInterface manager(Logind::serviceName(), Logind::managerPath(), QDBusConnection::systemBus());
                manager.UnlockSession(m_reuseSessionId);
                manager.ActivateSession(m_reuseSessionId);
            } else {
                if (qobject_cast<XorgDisplayServer *>(m_displayServer))
                    m_auth->setCookie(qobject_cast<XorgDisplayServer *>(m_displayServer)->cookie());
            }

            // save last user and last session
            saveLastUserAndSession(m_auth->user());

            if (m_socket)
                emit loginSucceeded(m_socket);
        } else if (m_socket) {
            qDebug() << "Authentication for user " << user << " failed";
            emit loginFailed(m_socket);
        }
        m_socket = nullptr;
    }

    void Display::slotAuthInfo(const QString &message, Auth::Info info) {
        qWarning() << "Authentication information:" << info << message;

        if (!m_socket)
            return;

        m_socketServer->informationMessage(m_socket, message);
    }

    void Display::slotAuthError(const QString &message, Auth::Error error) {
        qWarning() << "Authentication error:" << error << message;

        if (!m_socket)
            return;

        m_socketServer->informationMessage(m_socket, message);
        if (error == Auth::ERROR_AUTHENTICATION)
            emit loginFailed(m_socket);
    }

    void Display::slotHelperFinished(Auth::HelperExitStatus status) {
        if (m_biometricActiveSession)
            return;

        // Don't restart greeter and display server unless sddm-helper exited
        // with an internal error or the user session finished successfully,
        // we want to avoid greeter from restarting when an authentication
        // error happens (in this case we want to show the message from the
        // greeter
        if (status != Auth::HELPER_AUTH_ERROR)
            stop();
    }

    void Display::slotRequestChanged() {
        if (m_auth->request()->prompts().length() == 1) {
            m_auth->request()->prompts()[0]->setResponse(qPrintable(m_passPhrase));
            m_auth->request()->done();
        } else if (m_auth->request()->prompts().length() == 2) {
            m_auth->request()->prompts()[0]->setResponse(qPrintable(m_auth->user()));
            m_auth->request()->prompts()[1]->setResponse(qPrintable(m_passPhrase));
            m_auth->request()->done();
        }
    }

    void Display::slotSessionStarted(bool success) {
        qDebug() << "Session started" << success;
        if (success) {
            QTimer::singleShot(5000, m_greeter, &Greeter::stop);
        }
    }

    void Display::slotBiometricRequestChanged() {
        if (m_biometricAuth->request()->prompts().isEmpty())
            return;
        qWarning() << "Biometric authentication requested interactive prompt, pausing";
        m_biometricStopping = true;
        m_biometricAuth->stop();
        m_biometricStopping = false;
        if (m_greeterSocket)
            m_socketServer->biometricStateChanged(m_greeterSocket, BiometricPaused);
    }

    void Display::slotBiometricAuthenticationFinished(const QString &user, bool success) {
        if (!success) {
            qDebug() << "Biometric authentication for user" << user << "did not succeed";
            return;
        }

        if (m_sessionEstablished) {
            m_biometricStopping = true;
            m_biometricAuth->stop();
            m_biometricStopping = false;
            return;
        }

        m_sessionEstablished = true;
        m_biometricActiveSession = true;
        m_socket = nullptr;
        m_auth->stop();

        qDebug() << "Biometric authentication for user" << user << "successful";

        m_reuseSessionId = m_biometricReuseSessionId;
        prepareSessionLaunch(m_biometricAuth, m_biometricSession);

        if (!m_reuseSessionId.isNull()) {
            OrgFreedesktopLogin1ManagerInterface manager(Logind::serviceName(), Logind::managerPath(), QDBusConnection::systemBus());
            manager.UnlockSession(m_reuseSessionId);
            manager.ActivateSession(m_reuseSessionId);
        } else {
            if (qobject_cast<XorgDisplayServer *>(m_displayServer))
                m_biometricAuth->setCookie(qobject_cast<XorgDisplayServer *>(m_displayServer)->cookie());
        }

        saveLastUserAndSession(m_biometricAuth->user());

        if (m_greeterSocket) {
            m_socketServer->biometricStateChanged(m_greeterSocket, BiometricAuthenticated);
            emit loginSucceeded(m_greeterSocket);
        }
    }

    void Display::slotBiometricSessionStarted(bool success) {
        qDebug() << "Biometric session started" << success;
        if (success) {
            QTimer::singleShot(5000, m_greeter, &Greeter::stop);
        }
    }

    void Display::slotBiometricHelperFinished(Auth::HelperExitStatus status) {
        if (m_biometricActiveSession) {
            if (status != Auth::HELPER_AUTH_ERROR)
                stop();
            return;
        }
        if (m_biometricStopping) {
            m_biometricStopping = false;
            return;
        }
        if (!m_sessionEstablished && m_greeterSocket) {
            m_socketServer->biometricStateChanged(m_greeterSocket, BiometricPaused);
        }
    }

    void Display::slotBiometricAuthInfo(const QString &message, Auth::Info info) {
        qDebug() << "Biometric authentication information:" << info << message;
        if (m_greeterSocket)
            m_socketServer->biometricInfoMessage(m_greeterSocket, message);
    }

    void Display::slotBiometricAuthError(const QString &message, Auth::Error error) {
        qWarning() << "Biometric authentication error:" << error << message;
        if (m_greeterSocket)
            m_socketServer->biometricErrorMessage(m_greeterSocket, message);
    }
}
