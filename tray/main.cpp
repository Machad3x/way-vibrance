/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later
*/

// Way Vibrance tray controller: the Linux/Wayland (KDE) counterpart of
// vibrance-gui. Talks to the "wayvibrance" KWin effect over D-Bus for
// flicker-free live adjustments.

#include "i18n_p.h"
#include "resetbutton_p.h"
#include "sliders_p.h"
#include "style_p.h"
#include "switch_p.h"
#include "version_p.h"
#include "dbus_security_p.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QPointer>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFont>
#include <QAction>
#include <QIcon>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QImage>
#include <QKeyEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QAbstractButton>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QPainter>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QStyle>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>
#include <QUrl>
#include <QVBoxLayout>

#include <cmath>
#include <functional>
#include <utility>

#include <KAboutData>
#include <KConfigGroup>
#include <KDBusService>
#include <KDesktopFile>
#include "common_limits.h"
#include <KGlobalAccel>
#include <KGlobalShortcutInfo>
#include <KSharedConfig>

static constexpr auto s_effectId = "wayvibrance";

// Effect-services probe order for ensureEffectLoaded (see tryLoadEffectVia).
static constexpr const char *kServices[] = {"org.kde.KWin", "org.kde.kwin.Effects"};
static constexpr auto s_vibranceService = "org.wayvibrance";
static constexpr auto s_vibrancePath = "/Vibrance";
static constexpr auto s_vibranceInterface = "org.wayvibrance";
static constexpr auto s_toggleActionId = "toggle-vibrance";
static constexpr int kMinPercent = 0;
static constexpr int kMaxPercent = 200;
static constexpr int kRgbMinPercent = 0;
static constexpr int kRgbMaxPercent = 200;

// Same ceilings the effect enforces on D-Bus input — the tray mirrors them
// so a hostile emitter cannot inflate the UI list or the parsed fields.
static constexpr int kRefreshTimeoutMs = 3000;

/** Finite + within the effect's accepted range; the UI speaks percents. */
static bool saneFactor(const QVariant &v, double &out)
{
    if (v.metaType().id() != QMetaType::Double || !std::isfinite(v.toDouble())) {
        return false;
    }
    out = qBound(0.0, v.toDouble(), 2.0);
    return true;
}

/** Same ceilings applied to a profile list from any source (signal or
 *  method reply): count, per-entry pattern length, per-entry total size. */
static QStringList sanitizeRuleList(const QStringList &in)
{
    QStringList rules = in;
    if (rules.size() > kMaxAppRules) {
        rules = rules.mid(0, kMaxAppRules);
    }
    rules.removeIf([](const QString &e) {
        const int sep = e.indexOf(QLatin1Char('|'));
        const int patternLen = sep < 0 ? e.size() : sep;
        return e.isEmpty() || patternLen > kMaxPrefixedPatternLength || e.size() > 512;
    });
    return rules;
}

// Identity probes are synchronous by nature (the PID must be known before the
// interface is trusted), but they are bounded: a wedged bus must not freeze
// the tray for Qt's 25-second default per call.

/**
 * Bridges the UI to the effect over D-Bus, coalescing slider movements so
 * the compositor is not hammered with repaints on every event.
 */
class VibranceController : public QObject
{
    Q_OBJECT

public:
    explicit VibranceController(QObject *parent = nullptr)
        : QObject(parent)
        , m_watcher(QString::fromLatin1(s_vibranceService),
                    QDBusConnection::sessionBus(),
                    QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration)
    {
        m_timer.setSingleShot(true);
        m_timer.setInterval(40);
        connect(&m_timer, &QTimer::timeout, this, &VibranceController::flush);

        m_rgbTimer.setSingleShot(true);
        m_rgbTimer.setInterval(40);
        connect(&m_rgbTimer, &QTimer::timeout, this, &VibranceController::flushRGB);

        m_toggleAction = new QAction(QObject::tr("Toggle Way Vibrance"), this);
        m_toggleAction->setObjectName(QString::fromLatin1(s_toggleActionId));
        connect(m_toggleAction, &QAction::triggered, this, &VibranceController::toggleVibrance);

        // The file is the source of truth even before we talk to the daemon.
        m_toggleShortcut = storedToggleShortcut();

        connect(&m_watcher, &QDBusServiceWatcher::serviceRegistered,
                this, &VibranceController::onServiceRegistered);
        connect(&m_watcher, &QDBusServiceWatcher::serviceUnregistered,
                this, &VibranceController::onServiceUnregistered);

        // Well-known names are spoofable by any session peer, so signals are
        // trusted by UNIQUE sender identity: serviceOwnerChanged keeps the
        // current owner cached and onSignal() drops anything else. The initial
        // owner is resolved (with a bounded timeout) inside attachInterface().
        connect(&m_watcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
                [this](const QString &name, const QString &, const QString &newOwner) {
                    if (name != QLatin1String(s_vibranceService)) {
                        return;
                    }
                    if (newOwner == m_serviceOwner) {
                        return; // same connection still owns the name
                    }
                    // A direct owner swap must not inherit trust: drop the
                    // existing state first, then let attachInterface()
                    // re-resolve and re-verify the new owner (compositor-PID
                    // check included) before any signal reaches the UI.
                    // Delay re-attach by 100ms to tolerate KWin restarts and
                    // avoid accepting a transient owner during service handover.
                    detachInterface();
                    m_serviceOwner = newOwner;
                    if (!newOwner.isEmpty()) {
                        QTimer::singleShot(100, this, [this] { attachInterface(); });
                    }
                });

        // The effect may already be running (loaded by a previous session's
        // configuration); attachInterface() resolves the owner with a bounded
        // timeout and returns silently when the name is not currently owned.
        attachInterface();
    }

    bool effectAvailable() const { return m_attached; }

    /** The QAction backing the configurable global hotkey (toggle on/off). */
    QAction *toggleAction() const { return m_toggleAction; }

    /** Loads the effect into KWin if it is not already running. */
    void ensureEffectLoaded()
    {
        // KWin 6.8+ hosts the /Effects object under the org.kde.KWin service;
        // older setups also exported a dedicated org.kde.kwin.Effects service.
        // Try both, same interface.
        tryLoadEffectVia(QLatin1String(kServices[0]), 1);
    }

private:
    /**
     * Async probe chain over the KWin effect services: isEffectLoaded with
     * a bounded timeout (a wedged compositor cannot freeze the tray), then
     * loadEffect. If the effect comes up it registers org.wayvibrance and the
     * service watcher attaches to it; an explicit refusal is reported.
     */
    void tryLoadEffectVia(const QString &service, int fallbacksLeft)
    {
        QDBusMessage probe = QDBusMessage::createMethodCall(
            service, QStringLiteral("/Effects"),
            QStringLiteral("org.kde.kwin.Effects"),
            QStringLiteral("isEffectLoaded"));
        probe.setArguments({QString::fromLatin1(s_effectId)});
        QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(probe, kRefreshTimeoutMs);
        auto *watcher = new QDBusPendingCallWatcher(call, this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
                [this, service, fallbacksLeft](QDBusPendingCallWatcher *w) {
                    const bool isError = w->isError();
                    const bool known = !isError && w->reply().arguments().value(0).toBool();
                    w->deleteLater();
                    if (known) {
                        return; // already running: the watcher will have attached
                    }
                    if (isError && fallbacksLeft > 0) {
                        tryLoadEffectVia(QLatin1String(kServices[1]), fallbacksLeft - 1);
                        return;
                    }
                    // Plain async message: constructing a QDBusInterface here
                    // would introspect the service synchronously (Qt's 25 s
                    // default timeout), defeating the bounded probe above.
                    const auto fireLoad = [this](const QString &target) {
                        QDBusMessage load = QDBusMessage::createMethodCall(
                            target, QStringLiteral("/Effects"),
                            QStringLiteral("org.kde.kwin.Effects"),
                            QStringLiteral("loadEffect"));
                        load.setArguments({QString::fromLatin1(s_effectId)});
                        auto *loading = new QDBusPendingCallWatcher(
                            QDBusConnection::sessionBus().asyncCall(load, kRefreshTimeoutMs), this);
                        connect(loading, &QDBusPendingCallWatcher::finished, this,
                                [this](QDBusPendingCallWatcher *l) {
                                    l->deleteLater();
                                    // An error only means this service is absent.
                                    if (!l->isError() && !l->reply().arguments().value(0).toBool()
                                        && !m_attached) {
                                        Q_EMIT effectLoadRefused();
                                    }
                                });
                    };
                    fireLoad(service);
                    if (service != QLatin1String(kServices[0])) {
                        // Both probes failed: the primary service's probe may
                        // have errored transiently even though loadEffect
                        // would work there (KWin 6.8+ hosts /Effects under
                        // org.kde.KWin). loadEffect is idempotent, so firing
                        // at both services costs nothing and covers the case
                        // where the fallback service does not exist at all.
                        fireLoad(QLatin1String(kServices[0]));
                    }
                });
    }

public:
    void requestVibrancePercent(int percent)
    {
        m_pendingPercent = percent;
        // Throttle, not debounce: restarting a running timer would hold every
        // update back until the slider stops moving.
        if (!m_timer.isActive()) {
            m_timer.start();
        }
    }

    void requestVibranceEnabled(bool enabled)
    {
        send(QStringLiteral("setEnabled"), {enabled});
    }

    void requestPrimaryOnly(bool primaryOnly)
    {
        if (m_attached) {
            send(QStringLiteral("setPrimaryOnly"), {primaryOnly});
            QTimer::singleShot(160, this, &VibranceController::refreshState);
        }
    }

    /** Async screen list pull; result (sanitized) arrives via
     *  screenListFromEffect(name, entries). A hung compositor can no
     *  longer block whoever opened the monitor dropdown. */
    void requestScreenList(const QString &currentName)
    {
        if (!m_attached) {
            Q_EMIT screenListFromEffect(currentName, {});
            return;
        }
        QDBusMessage msg = QDBusMessage::createMethodCall(
            m_serviceOwner,
            QString::fromLatin1(s_vibrancePath),
            QString::fromLatin1(s_vibranceInterface),
            QStringLiteral("screenList"));
        QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(msg, kRefreshTimeoutMs);
        auto *watcher = new QDBusPendingCallWatcher(call, this);
        watcher->setProperty("currentName", currentName);
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
                [this](QDBusPendingCallWatcher *w) {
                    const QString name = w->property("currentName").toString();
                    QStringList entries = w->isError()
                        ? QStringList()
                        : w->reply().arguments().value(0).toStringList();
                    w->deleteLater();
                    if (entries.size() > 64) { // hostile-emitter ceiling
                        entries = entries.mid(0, 64);
                    }
                    entries.removeIf([](const QString &e) { return e.size() > 512; });
                    Q_EMIT screenListFromEffect(name, entries);
                });
    }

    /** Empty name selects "automatic" (first output) on the effect side. */
    void requestSetPrimaryOutput(const QString &name)
    {
        if (m_attached) {
            send(QStringLiteral("setPrimaryOutputName"), {name});
            QTimer::singleShot(160, this, &VibranceController::refreshState);
        }
    }

    bool primaryOutputSupported() const { return m_primaryOutputSupported; }

    /**
     * Pulls the full current state from the effect and re-emits it as if it
     * had changed remotely, so every slider/checkbox is truthful even if a
     * D-Bus signal was ever missed (and on startup, before any change).
     */
    /**
     * Pull the full effect state asynchronously: eight state queries (plus
     * one conditional capability Introspect) with a bounded timeout never
     * block the GUI thread — a busy or hung KWin can
     * no longer freeze the tray (the old sequential blocking form could
     * stall it for the bus timeout per call). Replies are validated exactly
     * like signal arguments; a monotonic sequence stamp keeps stale rounds
     * (and anything in flight across a detach) from touching the UI.
     */
    void refreshState()
    {
        if (!m_attached) {
            return;
        }
        const quint64 seq = ++m_refreshSeq;
        m_gainMask = 0;
        const auto issue = [this, seq](const QString &method) {
            QDBusMessage msg = QDBusMessage::createMethodCall(
                m_serviceOwner,
                QString::fromLatin1(s_vibrancePath),
                QString::fromLatin1(s_vibranceInterface),
                method);
            const QDBusPendingCall call =
                QDBusConnection::sessionBus().asyncCall(msg, kRefreshTimeoutMs);
            auto *watcher = new QDBusPendingCallWatcher(call, this);
            watcher->setProperty("kind", method);
            watcher->setProperty("seq", seq);
            connect(watcher, &QDBusPendingCallWatcher::finished,
                    this, &VibranceController::onRefreshReply);
        };
        static const char *const kQueries[] = {
            "vibrance", "enabled", "primaryOnly", "primaryOutputName",
            "redGain", "greenGain", "blueGain", "appRules", "pausedAppRules",
        };
        for (const char *query : kQueries) {
            issue(QLatin1String(query));
        }
    }


    void requestRGBGains(double red, double green, double blue)
    {
        m_pendingRed = red;
        m_pendingGreen = green;
        m_pendingBlue = blue;
        m_rgbPending = true;
        if (!m_rgbTimer.isActive()) {
            m_rgbTimer.start();
        }
    }

    void requestSetAppRuleFull(const QString &prefixedPattern, double vibrance,
                               double red, double green, double blue)
    {
        if (!m_attached) {
            return;
        }
        if (m_profilesFull) {
            send(QStringLiteral("setAppRuleFull"),
                 {prefixedPattern, vibrance, red, green, blue});
        } else {
            // Older effect: vibrance-only fallback (gains are not offered in
            // the dialog in this mode anyway).
            send(QStringLiteral("setAppRule"), {prefixedPattern, vibrance});
        }
        QTimer::singleShot(120, this, &VibranceController::refreshState);
    }

    /** Cosmetic list label; matching keeps using the pattern. */
    void requestSetAppRuleName(const QString &prefixedPattern, const QString &name)
    {
        if (m_attached && m_profilesFull) {
            send(QStringLiteral("setAppRuleName"), {prefixedPattern, name});
            QTimer::singleShot(120, this, &VibranceController::refreshState);
        }
    }

    void requestRemoveAppRule(const QString &prefixedPattern)
    {
        if (m_attached) {
            send(QStringLiteral("removeAppRule"), {prefixedPattern});
            QTimer::singleShot(120, this, &VibranceController::refreshState);
        }
    }

    /** Keeps a profile in the list without applying it (or applies it again). */
    void requestSetAppRulePaused(const QString &prefixedPattern, bool paused)
    {
        if (m_attached && m_pauseSupported) {
            send(QStringLiteral("setAppRulePaused"), {prefixedPattern, paused});
            QTimer::singleShot(120, this, &VibranceController::refreshState);
        }
    }

    /** Resource class (Wayland app_id / X11 WM_CLASS) of the last focused app. */
    /** Async "last focused app id" pull for the dialog pre-fill button;
     *  cb runs on the reply (empty on error/timeout). A second click while
     *  pending is ignored instead of stacking dialogs. */
    void requestLastFocusedAppId(std::function<void(const QString &)> cb)
    {
        if (m_lastFocusedPending) {
            return; // a reply for the earlier click is already coming; no dialog stacking
        }
        if (!m_attached) {
            cb(QString()); // no effect: open the dialog with an empty pre-fill (as before)
            return;
        }
        m_lastFocusedPending = true;
        m_lastFocusedCb = std::move(cb);
        // Replies already in flight from an earlier attachment (or an earlier
        // click after a detach) must not consume this click's callback.
        const quint64 seq = ++m_lastFocusedSeq;
        QDBusMessage msg = QDBusMessage::createMethodCall(
            m_serviceOwner,
            QString::fromLatin1(s_vibrancePath),
            QString::fromLatin1(s_vibranceInterface),
            QStringLiteral("lastFocusedAppId"));
        QDBusPendingCall call = QDBusConnection::sessionBus().asyncCall(msg, kRefreshTimeoutMs);
        auto *watcher = new QDBusPendingCallWatcher(call, this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
                [this, seq](QDBusPendingCallWatcher *w) {
                    const QString id = w->isError()
                        ? QString()
                        : w->reply().arguments().value(0).toString().left(1024);
                    w->deleteLater();
                    if (seq != m_lastFocusedSeq) {
                        return; // detached or superseded meanwhile
                    }
                    m_lastFocusedPending = false;
                    auto cb = std::exchange(m_lastFocusedCb, nullptr);
                    if (cb) {
                        cb(id); // bounded even if the effect were older/hostile
                    }
                });
    }


    bool profilesSupported() const { return m_profilesSupported; }
    /** True when the connected effect understands gains + display names. */
    bool profilesFullApi() const { return m_profilesSupported && m_profilesFull; }

    /**
     * (Re)registers the toggle hotkey with KGlobalAccel and persists the
     * choice in our own config (wayvibrancerc). The application's own
     * component cannot be read back reliably from the daemon at startup
     * (the daemon introspects us while we are still registering), so
     * wayvibrancerc is the source of truth and we re-register every
     * session. An empty sequence unbinds the hotkey — using
     * removeAllShortcuts(), because setGlobalShortcut() with an empty
     * list is a no-op.
     */
    bool registerToggleShortcut(const QKeySequence &sequence)
    {
        m_toggleShortcut = sequence;
        bool ok = true;
        if (sequence.isEmpty()) {
            KGlobalAccel::self()->removeAllShortcuts(m_toggleAction);
        } else {
            ok = KGlobalAccel::self()->setGlobalShortcut(m_toggleAction, sequence);
        }
        saveToggleShortcut(sequence);
        return ok;
    }

    QKeySequence toggleShortcut() const { return m_toggleShortcut; }
    bool shortcutsReady() const { return m_shortcutsReady; }
    bool externalChangesAccepted() const { return m_externalsTrusted; }

    /**
     * Runs from the event loop shortly after startup: wipes any state the
     * daemon kept for our action (older builds registered Meta+V and the
     * daemon pushes that stale binding back to us as soon as we listen!)
     * and re-applies exactly what wayvibrancerc says. External edits (e.g.
     * System Settings) are only mirrored into our config after a short
     * grace period, so the stale startup burst cannot poison the file.
     */
    void applyStartupShortcut()
    {
        KGlobalAccel::self()->removeAllShortcuts(m_toggleAction);
        if (!m_toggleShortcut.isEmpty()) {
            KGlobalAccel::self()->setGlobalShortcut(m_toggleAction, m_toggleShortcut);
        }
        m_shortcutsReady = true;
        QTimer::singleShot(3000, this, [this] { m_externalsTrusted = true; });
    }

    /** Our own, reliable persistence for the captured hotkey. */
    static QKeySequence storedToggleShortcut()
    {
        auto config = KSharedConfig::openConfig(QStringLiteral("wayvibrancerc"));
        const KConfigGroup group(config, QStringLiteral("Shortcuts"));
        // Key name bumped from "ToggleShortcut": the old key could hold a
        // Meta+V value poisoned by the startup race fixed here.
        return QKeySequence(group.readEntry("GlobalToggleShortcut", QString()));
    }

    static void saveToggleShortcut(const QKeySequence &sequence)
    {
        auto config = KSharedConfig::openConfig(QStringLiteral("wayvibrancerc"));
        KConfigGroup group(config, QStringLiteral("Shortcuts"));
        group.writeEntry("GlobalToggleShortcut", sequence.toString());
        // Drop the poisoned legacy key if present.
        group.deleteEntry("ToggleShortcut");
        config->sync();
    }

Q_SIGNALS:
    void availableChanged(bool available);
    /** KWin answered loadEffect with "no" (typically a plugin/KWin version mismatch). */
    void effectLoadRefused();
    /** Emitted when the value changed remotely (effect/CLI), not by this UI. */
    void vibranceFromEffect(double value);
    void enabledFromEffect(bool enabled);
    void rgbGainsFromEffect(double red, double green, double blue);
    void primaryOnlyFromEffect(bool primaryOnly);
    /** Monitor-picker capability + current selection from the effect. */
    void primaryOutputStateFromEffect(bool supported, const QString &name);
    void screenListFromEffect(const QString &name, const QStringList &entries);
    void appRulesFromEffect(const QStringList &rules);
    /** Prefixed patterns of the paused profiles; @p supported is false on
     *  effect builds from before profiles could be paused. */
    void pausedRulesFromEffect(bool supported, const QStringList &prefixedPatterns);
    /** False while talking to an effect build that has no per-app profiles. */
    void profilesSupportChanged(bool supported);

private Q_SLOTS:
    /**
     * Single catch-all D-Bus signal receiver (see attachInterface): Qt's
     * typed string-based bus.connect() silently receives nothing with this
     * Qt/dbus-broker combination, while the generic QDBusMessage form does
     * deliver. So we subscribe once and fan out here.
     */
    void onSignal(const QDBusMessage &msg)
    {
        if (msg.interface() != QLatin1String(s_vibranceInterface)
            || msg.path() != QLatin1String(s_vibrancePath)) {
            return;
        }
        // Only the connection that currently OWNS the well-known name is
        // trusted (that owner is kept fresh via serviceOwnerChanged).
        if (m_serviceOwner.isEmpty() || msg.service() != m_serviceOwner || !m_attached) {
            return;
        }
        const QList<QVariant> args = msg.arguments();
        const QString member = msg.member();
        if (member == QLatin1String("vibranceChanged") && args.size() == 1) {
            double v = 0.0;
            if (saneFactor(args.at(0), v)) {
                onVibranceChanged(v);
            }
        } else if (member == QLatin1String("enabledChanged") && args.size() == 1) {
            if (args.at(0).metaType().id() == QMetaType::Bool) {
                onEnabledChanged(args.at(0).toBool());
            }
        } else if (member == QLatin1String("rgbGainsChanged") && args.size() == 3) {
            double r = 0.0, g = 0.0, b = 0.0;
            if (saneFactor(args.at(0), r) && saneFactor(args.at(1), g) && saneFactor(args.at(2), b)) {
                onRGBGainsChanged(r, g, b);
            }
        } else if (member == QLatin1String("primaryOnlyChanged") && args.size() == 1) {
            if (args.at(0).metaType().id() == QMetaType::Bool) {
                onPrimaryOnlyChanged(args.at(0).toBool());
            }
        } else if (member == QLatin1String("primaryOutputNameChanged") && args.size() == 1) {
            if (args.at(0).metaType().id() == QMetaType::QString) {
                m_primaryOutputSupported = true;
                Q_EMIT primaryOutputStateFromEffect(true, args.at(0).toString().left(kMaxOutputNameLength));
            }
        } else if (member == QLatin1String("appRulesChanged") && args.size() == 1) {
            onAppRulesChanged(sanitizeRuleList(args.at(0).toStringList()));
        } else if (member == QLatin1String("pausedAppRulesChanged") && args.size() == 1) {
            m_pauseSupported = true;
            Q_EMIT pausedRulesFromEffect(true, sanitizeRuleList(args.at(0).toStringList()));
        }
    }

    void onVibranceChanged(double value)
    {
        // A queued local change is newer than this echo: showing it would
        // pull the slider back under the user's pointer.
        if (m_pendingPercent >= 0) {
            return;
        }
        Q_EMIT vibranceFromEffect(value);
    }

    void onAppRulesChanged(const QStringList &rules)
    {
        Q_EMIT appRulesFromEffect(rules);
    }

    void onEnabledChanged(bool enabled)
    {
        Q_EMIT enabledFromEffect(enabled);
    }

    void onRGBGainsChanged(double red, double green, double blue)
    {
        if (m_rgbPending) {
            return; // a queued local change is newer (see onVibranceChanged)
        }
        Q_EMIT rgbGainsFromEffect(red, green, blue);
    }

    void onPrimaryOnlyChanged(bool primaryOnly)
    {
        Q_EMIT primaryOnlyFromEffect(primaryOnly);
    }

    /** One completed refresh query (see refreshState). */
    void onRefreshReply(QDBusPendingCallWatcher *watcher)
    {
        const quint64 seq = watcher->property("seq").toULongLong();
        const QString kind = watcher->property("kind").toString();
        const bool isError = watcher->isError();
        const QDBusMessage reply = watcher->reply(); // is an error message when isError
        watcher->deleteLater();
        if (seq != m_refreshSeq || !m_attached) {
            return; // stale round (or detached meanwhile)
        }
        const QList<QVariant> args = reply.arguments();
        double factor = 1.0;
        if (kind == QLatin1String("vibrance")) {
            if (!isError && args.size() == 1 && saneFactor(args.at(0), factor)) {
                onVibranceChanged(factor);
            }
        } else if (kind == QLatin1String("enabled")) {
            if (!isError && args.size() == 1 && args.at(0).metaType().id() == QMetaType::Bool) {
                onEnabledChanged(args.at(0).toBool());
            }
        } else if (kind == QLatin1String("primaryOnly")) {
            if (!isError && args.size() == 1 && args.at(0).metaType().id() == QMetaType::Bool) {
                onPrimaryOnlyChanged(args.at(0).toBool());
            }
        } else if (kind == QLatin1String("primaryOutputName")) {
            // Monitor-picking support: older effects answer UnknownMethod; we
            // then hide the dropdown instead of pushing into a void.
            m_primaryOutputSupported = !isError;
            Q_EMIT primaryOutputStateFromEffect(m_primaryOutputSupported,
                                                m_primaryOutputSupported
                                                    ? args.value(0).toString().left(kMaxOutputNameLength)
                                                    : QString());
        } else if (kind == QLatin1String("redGain") || kind == QLatin1String("greenGain")
                   || kind == QLatin1String("blueGain")) {
            const int channel = kind.at(0) == QLatin1Char('r') ? 0 : (kind.at(0) == QLatin1Char('g') ? 1 : 2);
            const int bit = 1 << channel;
            if (isError || args.size() != 1 || !saneFactor(args.at(0), factor)) {
                m_gainMask |= 8; // poison: do not push a partial/invalid triplet
                return;
            }
            m_gainsAccum[channel] = factor;
            m_gainMask |= bit;
            if ((m_gainMask & 0b111) == 0b111 && !(m_gainMask & 8)) {
                onRGBGainsChanged(m_gainsAccum[0], m_gainsAccum[1], m_gainsAccum[2]);
            }
        } else if (kind == QLatin1String("appRules")) {
            // Per-app profiles: an effect older than this feature answers
            // UnknownMethod — hide the UI instead of pretending the rules apply.
            setProfilesSupported(!isError);
            if (!isError) {
                onAppRulesChanged(sanitizeRuleList(args.value(0).toStringList()));
                // Fine-grained capability: profiles with per-channel gains and
                // display names need the newer setAppRuleFull/setAppRuleName.
                QDBusMessage introspect = QDBusMessage::createMethodCall(
                    m_serviceOwner,
                    QString::fromLatin1(s_vibrancePath),
                    QStringLiteral("org.freedesktop.DBus.Introspectable"),
                    QStringLiteral("Introspect"));
                const QDBusPendingCall call =
                    QDBusConnection::sessionBus().asyncCall(introspect, kRefreshTimeoutMs);
                auto *intro = new QDBusPendingCallWatcher(call, this);
                intro->setProperty("kind", QStringLiteral("__introspect"));
                intro->setProperty("seq", m_refreshSeq);
                connect(intro, &QDBusPendingCallWatcher::finished,
                        this, &VibranceController::onRefreshReply);
            } else {
                m_profilesFull = false;
            }
        } else if (kind == QLatin1String("pausedAppRules")) {
            // Until KWin restarts after an update, the effect in use may be
            // older than this app: it answers UnknownMethod and the switches
            // stay hidden.
            m_pauseSupported = !isError;
            Q_EMIT pausedRulesFromEffect(m_pauseSupported,
                                         isError ? QStringList()
                                                 : sanitizeRuleList(args.value(0).toStringList()));
        } else if (kind == QLatin1String("__introspect")) {
            m_profilesFull = !isError && reply.arguments().value(0).toString()
                                          .contains(QLatin1String("setAppRuleFull"));
        }
    }

    /** What the global hotkey runs: an atomic, server-side flip. */
    void toggleVibrance()
    {
        if (!m_attached) {
            // Not connected yet: bring the effect up; the next press toggles.
            ensureEffectLoaded();
            return;
        }
        // The effect flips its own state — no cached copy to go stale.
        send(QStringLiteral("toggleEnabled"));
        // Belt and braces: re-pull state shortly after so every checkbox and
        // the tooltip reflect reality even if the signal path misbehaves.
        QTimer::singleShot(160, this, &VibranceController::refreshState);
    }

private:
    /** Fire-and-forget call to the verified effect connection. Addressing
     *  the unique owner (not the well-known name) means a later owner swap
     *  can never receive our requests, and no synchronous introspection is
     *  involved. */
    void send(const QString &method, const QVariantList &args = {})
    {
        if (!m_attached) {
            return;
        }
        QDBusMessage msg = QDBusMessage::createMethodCall(
            m_serviceOwner,
            QString::fromLatin1(s_vibrancePath),
            QString::fromLatin1(s_vibranceInterface),
            method);
        msg.setArguments(args);
        QDBusConnection::sessionBus().asyncCall(msg, kRefreshTimeoutMs);
    }

    void setProfilesSupported(bool supported)
    {
        if (supported == m_profilesSupported) {
            return;
        }
        m_profilesSupported = supported;
        Q_EMIT profilesSupportChanged(supported);
    }

    void flushRGB()
    {
        if (!m_attached || !m_rgbPending) {
            return;
        }
        m_rgbPending = false;
        send(QStringLiteral("setRGBGains"), {m_pendingRed, m_pendingGreen, m_pendingBlue});
    }
    void flush()
    {
        if (!m_attached || m_pendingPercent < 0) {
            return;
        }
        const double value = m_pendingPercent / 100.0;
        m_pendingPercent = -1;
        send(QStringLiteral("setVibrance"), {value});
        // The effect stays silent when the value is unchanged, and echoes were
        // skipped while this one was queued: refresh every view from here.
        Q_EMIT vibranceFromEffect(value);
    }

    void attachInterface()
    {
        if (m_attached) {
            return;
        }
        const QString owner = serviceOwnerOf(QString::fromLatin1(s_vibranceService));
        if (owner.isEmpty()) {
            return; // not running (yet); serviceRegistered will bring us back
        }
        m_serviceOwner = owner;
        // Trust is anchored to the process, not the name: whoever grabbed
        // org.wayvibrance must BE the compositor running our effect.
        if (!ownerIsCompositor(m_serviceOwner)) {
            qWarning().noquote() << "Way Vibrance: org.wayvibrance is owned by a"
                                 << "non-compositor process; ignoring it";
            // Do not keep a rejected identity: if it lingers, a later swap
            // back to the same non-compositor value would compare equal and
            // skip the retry forever.
            m_serviceOwner.clear();
            return;
        }
        // No QDBusInterface here on purpose: its constructor introspects the
        // service synchronously (Qt's 25 s default timeout), which would undo
        // the bounded-probe design. Every call goes to this unique owner via
        // send()/asyncCall instead.
        m_attached = true;

        auto bus = QDBusConnection::sessionBus();
        // One generic subscription instead of five typed ones: with this
        // Qt/dbus-broker pair the typed string-based connects never deliver
        // (they register fine, then silently drop), while the empty-member
        // QDBusMessage form works and stays version-proof for new signals.
        // The empty service means "any sender" — path+interface already pin
        // it to our effect.
        bus.connect(QString(),
                    QString::fromLatin1(s_vibrancePath),
                    QString::fromLatin1(s_vibranceInterface),
                    QString(),
                    this,
                    SLOT(onSignal(QDBusMessage)));

        // Apply anything the user changed while the effect was away, then
        // refresh so the UI reconciles with whatever the compositor reports.
        flush();
        flushRGB();
        refreshState();
        Q_EMIT availableChanged(true);
    }

    void detachInterface()
    {
        if (!m_attached) {
            return;
        }
        auto bus = QDBusConnection::sessionBus();
        bus.disconnect(QString(),
                       QString::fromLatin1(s_vibrancePath),
                       QString::fromLatin1(s_vibranceInterface),
                       QString(),
                       this,
                       SLOT(onSignal(QDBusMessage)));
        ++m_refreshSeq; // drop any in-flight refresh replies with the old owner
        ++m_lastFocusedSeq; // and any last-focused reply from the old owner
        m_attached = false;
        m_lastFocusedPending = false;
        m_lastFocusedCb = nullptr;
        setProfilesSupported(false);
        // Capability is per effect build, not per tray: a reattach may land
        // on an older effect, and a stale "full" flag would make us send
        // setAppRuleFull to an interface that only knows setAppRule.
        m_profilesFull = false;
        m_pauseSupported = false;
        Q_EMIT availableChanged(false);
    }

    void onServiceRegistered(const QString &name)
    {
        if (name == QLatin1String(s_vibranceService)) {
            attachInterface();
        }
    }

    void onServiceUnregistered(const QString &name)
    {
        if (name == QLatin1String(s_vibranceService)) {
            detachInterface();
        }
    }

    bool m_attached = false; // talking to a verified effect connection
    QString m_serviceOwner; // unique bus name of the org.wayvibrance owner
    quint64 m_refreshSeq = 0;
    quint64 m_lastFocusedSeq = 0;
    bool m_lastFocusedPending = false;
    std::function<void(const QString &)> m_lastFocusedCb; // invalidates in-flight refreshes on detach/new round
    double m_gainsAccum[3] = {1.0, 1.0, 1.0};
    int m_gainMask = 0; // bits 0-2 arrived (r,g,b); bit 3 = poisoned
    QTimer m_timer;
    int m_pendingPercent = -1;
    QTimer m_rgbTimer;
    double m_pendingRed = 1.0;
    double m_pendingGreen = 1.0;
    double m_pendingBlue = 1.0;
    bool m_rgbPending = false;
    QAction *m_toggleAction = nullptr;
    QKeySequence m_toggleShortcut;
    bool m_shortcutsReady = false;
    bool m_externalsTrusted = false;
    bool m_profilesSupported = false;
    bool m_profilesFull = false;
    bool m_pauseSupported = false;
    bool m_primaryOutputSupported = false;
    QDBusServiceWatcher m_watcher;
};

// Behaviour/settings helpers — implemented further below, used by the window.
static bool autostartEnabled();
static void setAutostartEnabled(bool enabled);
static bool storedStartHidden();
static void saveStartHidden(bool hidden);
static QString storedLanguage();
static void saveLanguage(const QString &language);

// Event-loop exit code asking main() to start the app again.
static constexpr int kRestartExitCode = 100;
// Opens the window on its Settings page.
static constexpr auto kSettingsArgument = "--settings";

/**
 * Splits a serialized profile ("app:firefox|1.25[|r,g,b]") into the
 * prefixed pattern (as setAppRule expects), the vibrance percent and the
 * per-channel percents (default 100/100/100 when the profile has none).
 */
struct ProfileValues
{
    QString prefixedPattern;
    QString displayName;
    int vibrancePercent = 100;
    int redPercent = 100;
    int greenPercent = 100;
    int bluePercent = 100;
    bool hasGains = false;
};

static bool parseProfileEntry(const QString &entry, ProfileValues &out)
{
    // kind:pattern|vib[|r,g,b[|name]] — fields are positional; patterns and
    // names are guaranteed never to contain '|'.
    const QStringList fields = entry.split(QLatin1Char('|'));
    if (fields.size() < 2 || fields.size() > 4) {
        return false;
    }
    bool ok = false;
    const double vib = fields.at(1).toDouble(&ok);
    if (!ok || !std::isfinite(vib)) {
        return false;
    }
    if (fields.at(0).size() > kMaxPatternLength + 6) { // +6 covers the app:/title: prefix
        return false;
    }
    out.prefixedPattern = fields.at(0);
    out.vibrancePercent = qBound(0, static_cast<int>(qRound(qBound(0.0, vib, 2.0) * 100.0)), 200);
    if (fields.size() >= 3) {
        const QStringList gains = fields.at(2).split(QLatin1Char(','));
        if (gains.size() != 3) {
            return false;
        }
        const double r = gains.at(0).toDouble(&ok);
        if (!ok) {
            return false;
        }
        const double g = gains.at(1).toDouble(&ok);
        if (!ok) {
            return false;
        }
        const double b = gains.at(2).toDouble(&ok);
        if (!ok) {
            return false;
        }
        if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
            return false;
        }
        out.redPercent = qBound(0, static_cast<int>(qRound(qBound(0.0, r, 2.0) * 100.0)), 200);
        out.greenPercent = qBound(0, static_cast<int>(qRound(qBound(0.0, g, 2.0) * 100.0)), 200);
        out.bluePercent = qBound(0, static_cast<int>(qRound(qBound(0.0, b, 2.0) * 100.0)), 200);
        out.hasGains = out.redPercent != 100 || out.greenPercent != 100 || out.bluePercent != 100;
    }
    if (fields.size() == 4) {
        out.displayName = fields.at(3).left(kMaxNameLength);
    }
    return true;
}

/**
 * "org.kde.dolphin" -> "Dolphin", "steam_app_730" -> "Steam app 730".
 * App globs show the bare pattern (it is the meaningful part), title patterns keep
 * their prefix so the user sees what kind of rule it is.
 */
static QString friendlyAppName(const QString &prefixedPattern)
{
    const bool titleRule = prefixedPattern.startsWith(QLatin1String("title:"));
    const QString body = prefixedPattern.mid(titleRule ? 6 : 4);
    if (titleRule || body.contains(QLatin1Char('*')) || body.contains(QLatin1Char('?'))) {
        return titleRule ? prefixedPattern : body;
    }
    QString name = body.section(QLatin1Char('.'), -1);
    name.replace(QLatin1Char('_'), QLatin1Char(' '));
    if (name.isEmpty()) {
        return prefixedPattern; // fallback: never show an empty list label
    }
    name = name.at(0).toUpper() + name.mid(1);
    return name;
}

/** Icon for a profile: the app's own desktop entry, then the icon theme. */
static QIcon profileIcon(const QString &prefixedPattern)
{
    const bool titleRule = prefixedPattern.startsWith(QLatin1String("title:"));
    const QString id = prefixedPattern.mid(titleRule ? 6 : 4);
    // The pattern arrives over D-Bus: only a plain id may become a file name.
    const bool plainId = !titleRule && !id.isEmpty() && !id.contains(QLatin1Char('/'))
        && !id.contains(QLatin1Char('*')) && !id.contains(QLatin1Char('?'));
    if (plainId) {
        const QString entry = QStandardPaths::locate(QStandardPaths::ApplicationsLocation,
                                                     id + QStringLiteral(".desktop"));
        if (!entry.isEmpty()) {
            const QIcon icon = QIcon::fromTheme(KDesktopFile(entry).readIcon());
            if (!icon.isNull()) {
                return icon;
            }
        }
        for (const QString &name : {id, id.toLower(), id.section(QLatin1Char('.'), -1).toLower()}) {
            const QIcon icon = QIcon::fromTheme(name);
            if (!icon.isNull()) {
                return icon;
            }
        }
    }
    return QIcon::fromTheme(QStringLiteral("application-x-executable"),
                            QApplication::style()->standardIcon(QStyle::SP_FileIcon));
}

// ---------------------------------------------------------------------------
// Building blocks shared by the main window and the profile dialog
// ---------------------------------------------------------------------------

/** Grey, half transparent copy of @p icon. */
static QIcon fadedIcon(const QIcon &icon)
{
    QIcon faded;
    for (int size : {16, 22, 24, 32, 48, 64}) {
        QImage image = icon.pixmap(QSize(size, size), 1.0).toImage().convertToFormat(QImage::Format_ARGB32);
        for (int y = 0; y < image.height(); ++y) {
            auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
            for (int x = 0; x < image.width(); ++x) {
                const int grey = qGray(line[x]);
                line[x] = qRgba(grey, grey, grey, qAlpha(line[x]) * 55 / 100);
            }
        }
        faded.addPixmap(QPixmap::fromImage(image));
    }
    return faded;
}

/**
 * The app's logo: the installed icon, which a theme may override, or the
 * embedded copy when running from the build tree.
 */
static QIcon appIcon()
{
    return QIcon::fromTheme(QStringLiteral("wayvibrance"),
                            QIcon(QStringLiteral(":/icons/wayvibrance.svg")));
}

/** System tray icon: greyed out unless the effect is active. */
static QIcon trayIcon(bool active)
{
    const QIcon icon = appIcon();
    return active || icon.isNull() ? icon : fadedIcon(icon);
}

/** Card surface; colours come from the application sheet (wvCard). */
static QFrame *createCard(QWidget *parent)
{
    auto *card = new QFrame(parent);
    card->setProperty("wvCard", true);
    return card;
}

/** Label with a bold and optionally larger font, relative to the system one. */
static QLabel *createTitle(const QString &text, QWidget *parent, qreal scale)
{
    auto *label = new QLabel(text, parent);
    QFont font = label->font();
    font.setBold(true);
    // Style sheets may define fonts in pixels (pointSizeF() == -1).
    if (font.pointSizeF() > 0.0) {
        font.setPointSizeF(font.pointSizeF() * scale);
    } else if (font.pixelSize() > 0) {
        font.setPixelSize(qRound(font.pixelSize() * scale));
    }
    label->setFont(font);
    return label;
}

static QLabel *createHint(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setProperty("wvHint", true);
    label->setWordWrap(true);
    return label;
}

/** "Vibrance" card: title, reset, editable percentage and the slider. */
static QFrame *createVibranceCard(QWidget *parent, QSlider *&slider)
{
    auto *card = createCard(parent);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(6);

    slider = new wvslider::VibranceSlider(card);
    slider->setAccessibleName(QObject::tr("Vibrance"));
    auto *header = new QHBoxLayout();
    header->setSpacing(10);
    header->addWidget(createTitle(QObject::tr("Vibrance"), card, 1.1), 1);
    header->addWidget(createResetButton(card, slider, wvslider::kNeutral), 0, Qt::AlignVCenter);
    header->addWidget(wvslider::createPercentBox(card, slider), 0, Qt::AlignVCenter);
    layout->addLayout(header);
    layout->addWidget(slider);
    return card;
}

/** "Color balance" card: one row per RGB channel, plus a reset for all. */
static QFrame *createBalanceCard(QWidget *parent, QSlider *&red, QSlider *&green, QSlider *&blue)
{
    auto *card = createCard(parent);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(8);

    auto *resetAll = new QPushButton(QObject::tr("Reset"), card);
    resetAll->setToolTip(QObject::tr("Reset all three channels to 100%"));
    QSizePolicy policy = resetAll->sizePolicy();
    policy.setRetainSizeWhenHidden(true);
    resetAll->setSizePolicy(policy);
    auto *header = new QHBoxLayout();
    header->addWidget(createTitle(QObject::tr("Color balance"), card, 1.1), 1);
    header->addWidget(resetAll);
    layout->addLayout(header);

    // A grid keeps the sliders aligned whatever the channel names measure
    // in the current language.
    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);
    grid->setColumnStretch(1, 1);
    const QString names[] = {QObject::tr("Red"), QObject::tr("Green"), QObject::tr("Blue")};
    QSlider *sliders[3] = {};
    for (int i = 0; i < 3; ++i) {
        sliders[i] = new wvslider::ChannelSlider(i, card);
        sliders[i]->setAccessibleName(names[i]);
        grid->addWidget(new QLabel(names[i], card), i, 0);
        grid->addWidget(sliders[i], i, 1);
        grid->addWidget(createResetButton(card, sliders[i], wvslider::kNeutral), i, 2);
        grid->addWidget(wvslider::createPercentBox(card, sliders[i]), i, 3);
    }
    layout->addLayout(grid);
    red = sliders[0];
    green = sliders[1];
    blue = sliders[2];

    const auto updateReset = [resetAll, red, green, blue] {
        resetAll->setVisible(red->value() != wvslider::kNeutral
                             || green->value() != wvslider::kNeutral
                             || blue->value() != wvslider::kNeutral);
    };
    updateReset();
    for (QSlider *slider : sliders) {
        QObject::connect(slider, &QSlider::valueChanged, resetAll, updateReset);
    }
    QObject::connect(resetAll, &QPushButton::clicked, card, [red, green, blue] {
        red->setFocus(); // the button is about to hide itself
        red->setValue(wvslider::kNeutral);
        green->setValue(wvslider::kNeutral);
        blue->setValue(wvslider::kNeutral);
    });
    return card;
}

/** Sidebar row: the regular item plus an optional count at the far end. */
class NavDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static constexpr int CountRole = Qt::UserRole;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        // Always reserved, so the sidebar does not grow with the first profile.
        size.rwidth() += option.fontMetrics.horizontalAdvance(QString::number(kMaxAppRules)) + 24;
        return size;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);
        const int count = index.data(CountRole).toInt();
        if (count > 0) {
            painter->save();
            painter->setFont(option.font);
            const wvstyle::ThemeColors colors = wvstyle::themeColors(option.palette);
            painter->setPen(option.state & QStyle::State_Selected ? colors.text : colors.muted);
            painter->drawText(option.rect.adjusted(12, 0, -12, 0),
                              Qt::AlignVCenter
                                  | (option.direction == Qt::RightToLeft ? Qt::AlignLeft
                                                                         : Qt::AlignRight)
                                  | Qt::AlignAbsolute,
                              QString::number(count));
            painter->restore();
        }
    }
};

/** Sidebar list: exactly as wide as its longest (translated) entry. */
class NavList : public QListWidget
{
public:
    explicit NavList(QWidget *parent = nullptr)
        : QListWidget(parent)
    {
        setObjectName(QStringLiteral("wvNav"));
        setItemDelegate(new NavDelegate(this));
        setIconSize(QSize(22, 22));
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    }

    QSize sizeHint() const override
    {
        return QSize(qMax(160, sizeHintForColumn(0)) + 2 * frameWidth(),
                     QListWidget::sizeHint().height());
    }
};

/** Profile row: icon, name, pattern, vibrance gauge, value and a trash can. */
class ProfileDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    static constexpr int NameRole = Qt::UserRole + 1;
    static constexpr int DetailRole = Qt::UserRole + 2;
    static constexpr int PercentRole = Qt::UserRole + 3;
    static constexpr int PausedRole = Qt::UserRole + 4;
    static constexpr int PatternRole = Qt::UserRole + 5;
    static constexpr int SpokenRole = Qt::UserRole + 6; ///< item text without its paused note

    /// Clickable area of the trash can inside the row rectangle @p row.
    static QRect trashRect(Qt::LayoutDirection direction, const QRect &row)
    {
        return QStyle::visualRect(direction, row,
                                  QRect(row.right() + 1 - kTrashEnd - kTrash,
                                        row.top() + (row.height() - kTrash) / 2, kTrash, kTrash));
    }

    /// Clickable area of the on/off switch inside the row rectangle @p row.
    static QRect switchRect(Qt::LayoutDirection direction, const QRect &row)
    {
        const int x = row.width() - kTrashEnd - kTrash - 8 - 6 - 14 - kSwitch;
        return QStyle::visualRect(direction, row,
                                  QRect(row.left() + x, row.top() + (row.height() - kTrash) / 2,
                                        kSwitch, kTrash));
    }

    /// Row whose trash can is under the pointer, or -1.
    int hotTrashRow = -1;

    /// Whether the running effect can pause profiles.
    bool showSwitch = false;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override
    {
        return QSize(280, qMax(kIcon, 2 * option.fontMetrics.height()) + 18);
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const wvstyle::ThemeColors colors = wvstyle::themeColors(option.palette);
        const bool rtl = option.direction == Qt::RightToLeft;
        const QRect row = option.rect;
        const auto place = [&](int x, int width, int y, int height) {
            return QStyle::visualRect(option.direction, row,
                                      QRect(row.left() + x, y, width, height));
        };

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        const bool paused = showSwitch && index.data(PausedRole).toBool();
        // The controls of a paused row stay clear; what it would apply fades.
        const qreal controlOpacity = option.state & QStyle::State_Enabled ? 1.0 : 0.5;
        const qreal valueOpacity = paused ? controlOpacity * 0.45 : controlOpacity;
        painter->setOpacity(controlOpacity);
        QColor surface = colors.card;
        const bool selected = option.state & QStyle::State_Selected;
        if (selected || (option.state & QStyle::State_MouseOver)) {
            surface = selected ? colors.selection : colors.hover;
            painter->setPen(Qt::NoPen);
            painter->setBrush(surface);
            painter->drawRoundedRect(QRectF(row).adjusted(2, 2, -2, -2), 6, 6);
        }
        if (index.row() > 0) {
            painter->fillRect(QRect(row.left() + kMargin, row.top(), row.width() - 2 * kMargin, 1),
                              colors.border);
        }

        painter->setOpacity(valueOpacity);
        index.data(Qt::DecorationRole).value<QIcon>().paint(
            painter, place(kMargin, kIcon, row.top() + (row.height() - kIcon) / 2, kIcon));
        painter->setOpacity(controlOpacity);

        // Trailing columns, from the far end: trash can, chevron, switch,
        // value, gauge.
        const int valueWidth = option.fontMetrics.horizontalAdvance(QStringLiteral("200%")) + 4;
        const QRect trash = trashRect(option.direction, row);
        const bool hot = hotTrashRow == index.row() && (option.state & QStyle::State_Enabled);
        if (hot) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(wvstyle::blend(surface, colors.channel[0], 0.25));
            painter->drawRoundedRect(trash, 6, 6);
        }
        paintTrash(painter, trash, wvstyle::readableOn(surface, colors.channel[0], colors.text));

        const int chevronX = row.width() - kTrashEnd - kTrash - 8 - 6;
        const int valueX = chevronX - 12 - valueWidth - (showSwitch ? kSwitch + 16 : 0);
        const int gaugeX = valueX - 12 - kGauge;
        const QRectF chevron = place(chevronX, 5, row.center().y() - 4, 10);
        const qreal tip = rtl ? chevron.left() : chevron.right();
        const qreal base = rtl ? chevron.right() : chevron.left();
        painter->setPen(QPen(colors.muted, 1.4));
        painter->setBrush(Qt::NoBrush);
        painter->drawPolyline(QPolygonF({QPointF(base, chevron.top()),
                                         QPointF(tip, chevron.center().y()),
                                         QPointF(base, chevron.bottom())}));

        if (showSwitch) {
            QRectF track(QPointF(0, 0), wvswitch::Switch::trackSize());
            track.moveCenter(QRectF(switchRect(option.direction, row)).center());
            wvswitch::Switch::paintTrack(*painter, track, option.palette, QPalette::Active, surface,
                                         !paused, rtl);
        }

        painter->setOpacity(valueOpacity);
        const int percent = index.data(PercentRole).toInt();
        const Qt::Alignment leading = Qt::AlignVCenter | Qt::AlignAbsolute
            | (rtl ? Qt::AlignRight : Qt::AlignLeft);
        const Qt::Alignment trailing = Qt::AlignVCenter | Qt::AlignAbsolute
            | (rtl ? Qt::AlignLeft : Qt::AlignRight);
        painter->setPen(colors.text);
        painter->setFont(option.font);
        painter->drawText(place(valueX, valueWidth, row.top(), row.height()), trailing,
                          QStringLiteral("%1%").arg(percent));

        int textEnd = valueX - 12;
        if (gaugeX > kTextX + 140) { // a narrow window keeps the names instead
            wvslider::VibranceSlider::paintGroove(
                *painter, place(gaugeX, kGauge, row.center().y() - 2, 6), percent / 200.0,
                surface, rtl);
            // White mark at the exact value, outlined for light schemes.
            const QRectF gauge = place(gaugeX, kGauge, row.center().y() - 2, 6);
            const qreal along = gauge.width() * qBound(0, percent, 200) / 200.0;
            const qreal markX = rtl ? gauge.right() - along : gauge.left() + along;
            painter->setPen(QPen(colors.groove, 1.0));
            painter->setBrush(Qt::white);
            painter->drawRoundedRect(QRectF(markX - 2.0, gauge.center().y() - 8.0, 4.0, 16.0),
                                     1.5, 1.5);
            painter->setPen(colors.text);
            textEnd = gaugeX - 16;
        }

        const int textWidth = qMax(0, textEnd - kTextX);
        const int line = option.fontMetrics.height();
        const int top = row.top() + (row.height() - 2 * line) / 2;
        QFont bold = option.font;
        bold.setBold(true);
        painter->setFont(bold);
        painter->drawText(place(kTextX, textWidth, top, line), leading,
                          QFontMetrics(bold).elidedText(index.data(NameRole).toString(),
                                                        Qt::ElideRight, textWidth));
        painter->setFont(option.font);
        painter->setPen(selected ? colors.text : colors.muted);
        painter->drawText(place(kTextX, textWidth, top + line, line), leading,
                          option.fontMetrics.elidedText(index.data(DetailRole).toString(),
                                                        Qt::ElideRight, textWidth));
        painter->restore();
    }

private:
    /// Drawn here instead of taken from the icon theme: not every theme has a
    /// red one, and the colour has to stay readable on a selected row.
    static void paintTrash(QPainter *painter, const QRect &area, const QColor &color)
    {
        painter->save();
        painter->translate(QRectF(area).center());
        painter->setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->setBrush(Qt::NoBrush);
        painter->drawLine(QPointF(-7, -4.5), QPointF(7, -4.5));
        painter->drawPolyline(QPolygonF({QPointF(-2.5, -4.5), QPointF(-2.5, -7), QPointF(2.5, -7),
                                         QPointF(2.5, -4.5)}));
        painter->drawPolyline(QPolygonF({QPointF(-5.5, -4.5), QPointF(-4.7, 7), QPointF(4.7, 7),
                                         QPointF(5.5, -4.5)}));
        painter->drawLine(QPointF(-1.8, -1.5), QPointF(-1.6, 4));
        painter->drawLine(QPointF(1.8, -1.5), QPointF(1.6, 4));
        painter->restore();
    }

    static constexpr int kTrash = 28;
    static constexpr int kSwitch = wvswitch::Switch::trackSize().width();
    static constexpr int kTrashEnd = 8;
    static constexpr int kMargin = 14;
    static constexpr int kIcon = 32;
    static constexpr int kGauge = 110;
    static constexpr int kTextX = kMargin + kIcon + 12;
};

/**
 * Add/edit dialog for a per-app profile — its own window, mirroring the
 * global controls. Apply pushes the values to the effect immediately and
 * keeps the dialog open; OK closes it, asking to apply first when there
 * are unapplied edits.
 *
 * When the loaded effect predates the per-profile gains/display-name API
 * (fullApi == false), those sections are hidden instead of silently doing
 * nothing: pushes then fall back to plain setAppRule(vibrance).
 */
class ProfileDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ProfileDialog(bool fullApi, QWidget *parent = nullptr)
        : QDialog(parent)
    {
        setWindowTitle(tr("Per-app profile"));
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(16, 16, 16, 16);
        layout->setSpacing(10);

        auto *matchRow = new QHBoxLayout();
        m_kind = new QComboBox(this);
        m_kind->addItem(tr("App ID / class"));
        m_kind->addItem(tr("Window title"));
        m_pattern = new QLineEdit(this);
        m_pattern->setMaxLength(kMaxPatternLength);
        m_pattern->setPlaceholderText(QStringLiteral("firefox, *steam*, org.kde.dolphin…"));
        matchRow->addWidget(m_kind);
        matchRow->addWidget(m_pattern, 1);
        layout->addLayout(matchRow);
        connect(m_kind, &QComboBox::currentIndexChanged, this, [this] { markDirty(); });

        if (fullApi) {
            auto *nameRow = new QHBoxLayout();
            nameRow->addWidget(new QLabel(tr("Display name"), this));
            m_name = new QLineEdit(this);
            m_name->setMaxLength(kMaxNameLength);
            m_name->setPlaceholderText(tr("cosmetic — matching still uses the pattern"));
            nameRow->addWidget(m_name, 1);
            layout->addLayout(nameRow);
            connect(m_name, &QLineEdit::textChanged, this, [this] { markDirty(); });
        }

        // The same cards as the Global Color page. Values only reach the
        // effect through Apply/OK here, so a change just marks the dialog.
        layout->addWidget(createVibranceCard(this, m_vibSlider));
        connect(m_vibSlider, &QSlider::valueChanged, this, [this] { markDirty(); });
        if (fullApi) {
            layout->addWidget(createBalanceCard(this, m_redSlider, m_greenSlider, m_blueSlider));
            for (QSlider *slider : {m_redSlider, m_greenSlider, m_blueSlider}) {
                connect(slider, &QSlider::valueChanged, this, [this] { markDirty(); });
            }
        }
        layout->addStretch(1);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        buttons->addButton(QDialogButtonBox::Apply);
        m_okButton = buttons->button(QDialogButtonBox::Ok);
        m_applyButton = buttons->button(QDialogButtonBox::Apply);
        m_applyButton->setEnabled(false);
        // Only for a rule that exists on the effect (see setAppliedOnce).
        m_removeButton = new QPushButton(QIcon::fromTheme(QStringLiteral("edit-delete")),
                                         tr("Remove profile"), this);
        m_removeButton->setAutoDefault(false);
        m_removeButton->hide();
        connect(m_removeButton, &QPushButton::clicked, this, [this] {
            emit removeRequested();
            reject();
        });
        auto *buttonRow = new QHBoxLayout();
        buttonRow->addWidget(m_removeButton);
        buttonRow->addWidget(buttons, 1);
        layout->addLayout(buttonRow);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        connect(m_applyButton, &QAbstractButton::clicked, this, [this] {
            if (m_dirty) {
                emit applyRequested();
                m_dirty = false;
                updateButtons();
            }
        });
        connect(m_pattern, &QLineEdit::textChanged, this, [this] { markDirty(); });

        resize(sizeHint().expandedTo(QSize(520, 0)));
        updateButtons();
    }

    void setFields(bool titleKind, const QString &pattern, int vibrancePercent,
                   int redPercent = 100, int greenPercent = 100, int bluePercent = 100,
                   const QString &displayName = QString())
    {
        m_suppressDirty = true;
        m_kind->setCurrentIndex(titleKind ? 1 : 0);
        m_pattern->setText(pattern);
        if (m_name) {
            m_name->setText(displayName);
        }
        m_vibSlider->setValue(qBound(kMinPercent, vibrancePercent, kMaxPercent));
        if (m_redSlider) {
            m_redSlider->setValue(qBound(kRgbMinPercent, redPercent, kRgbMaxPercent));
            m_greenSlider->setValue(qBound(kRgbMinPercent, greenPercent, kRgbMaxPercent));
            m_blueSlider->setValue(qBound(kRgbMinPercent, bluePercent, kRgbMaxPercent));
        }
        m_suppressDirty = false;
        updateButtons();
    }

    /**
     * Whether the rule this dialog represents already exists on the effect
     * (edit of an existing profile) or was created by a previous Apply here.
     * A never-applied dialog saves silently on OK instead of asking about
     * "changes": pressing OK on a brand-new profile *is* the intent to save.
     */
    void setAppliedOnce(bool applied)
    {
        m_appliedOnce = applied;
        m_removeButton->setVisible(applied);
    }

    /** The pattern with its kind prefix, as the effect's setAppRule takes it. */
    QString prefixedPattern() const
    {
        const QString body = m_pattern->text().trimmed();
        return (m_kind->currentIndex() == 1 ? QStringLiteral("title:") : QStringLiteral("app:")) + body;
    }

    double ruleVibrance() const { return m_vibSlider->value() / 100.0; }
    double ruleRed() const { return m_redSlider ? m_redSlider->value() / 100.0 : 1.0; }
    double ruleGreen() const { return m_greenSlider ? m_greenSlider->value() / 100.0 : 1.0; }
    double ruleBlue() const { return m_blueSlider ? m_blueSlider->value() / 100.0 : 1.0; }
    QString ruleName() const { return m_name ? m_name->text().trimmed() : QString(); }
    bool hasGainsUi() const { return m_redSlider != nullptr; }

Q_SIGNALS:
    void applyRequested();
    void removeRequested();

protected:
    void done(int result) override
    {
        if (result == Accepted) {
            if (!m_appliedOnce) {
                // Brand-new profile (nothing on the effect yet): OK means
                // save, quietly — asking "apply changes?" would be noise.
                emit applyRequested();
            } else if (m_dirty) {
                const QMessageBox::StandardButton answer = QMessageBox::question(
                    this, tr("Apply changes?"),
                    tr("There are unapplied changes. Apply them before closing?"),
                    QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::Yes);
                if (answer == QMessageBox::Cancel) {
                    return;
                }
                if (answer == QMessageBox::Yes) {
                    emit applyRequested();
                }
            }
        }
        QDialog::done(result);
    }

private:
    void markDirty()
    {
        if (m_suppressDirty) {
            return;
        }
        m_dirty = true;
        updateButtons();
    }

    void updateButtons()
    {
        const QString body = m_pattern->text().trimmed();
        // '|' is our serialization separator — patterns containing it would
        // round-trip wrongly, so they are not accepted (the effect rejects
        // them too). Applying an invalid rename would remove the old rule and
        // have the new one refused, so Apply needs the same check as OK.
        const bool valid = !body.isEmpty() && !body.contains(QLatin1Char('|'));
        m_okButton->setEnabled(valid);
        m_applyButton->setEnabled(valid && m_dirty);
    }

    QComboBox *m_kind = nullptr;
    QLineEdit *m_pattern = nullptr;
    QLineEdit *m_name = nullptr;
    QSlider *m_vibSlider = nullptr;
    QSlider *m_redSlider = nullptr;
    QSlider *m_greenSlider = nullptr;
    QSlider *m_blueSlider = nullptr;
    QPushButton *m_removeButton = nullptr;
    QPushButton *m_okButton = nullptr;
    QAbstractButton *m_applyButton = nullptr;
    bool m_dirty = false;
    bool m_suppressDirty = false;
    bool m_appliedOnce = false;
};

// ---------------------------------------------------------------------------
// Update checking helpers
// ---------------------------------------------------------------------------

// Version string of this build, injected by CMake (single source of truth:
// project() VERSION in CMakeLists.txt).
#ifndef WAVERBANCE_VERSION
#define WAVERBANCE_VERSION "0.0.0"
#endif

class TrayWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit TrayWindow(VibranceController *controller, QWidget *parent = nullptr)
        : QMainWindow(parent)
    {
        setWindowTitle(tr("Way Vibrance"));

        auto *central = new QWidget(this);
        auto *columns = new QHBoxLayout(central);
        columns->setContentsMargins(0, 0, 0, 0);
        columns->setSpacing(0);
        columns->addWidget(createSidebar(central));

        // Capped and centred, so a maximized window does not stretch the
        // sliders across the whole screen.
        auto *column = new QWidget(central);
        column->setObjectName(QStringLiteral("wvContent"));
        column->setMaximumWidth(kMaxContentWidth);
        auto *content = new QVBoxLayout(column);
        content->setContentsMargins(24, 20, 24, 20);
        content->setSpacing(16);
        // The column takes all the width up to its cap; the spacers share
        // whatever is left beyond it.
        columns->addStretch(1);
        columns->addWidget(column, 1000);
        columns->addStretch(1);

        // Only shown while the effect is missing: what happened and the way
        // out, above whichever page is open.
        m_effectNotice = createCard(central);
        auto *noticeLayout = new QHBoxLayout(m_effectNotice);
        noticeLayout->setContentsMargins(16, 12, 16, 12);
        noticeLayout->setSpacing(12);
        m_noticeLabel = new QLabel(m_effectNotice);
        m_noticeLabel->setWordWrap(true);
        auto *loadButton = new QPushButton(tr("Load effect into KWin"), m_effectNotice);
        connect(loadButton, &QPushButton::clicked, this, [controller] { controller->ensureEffectLoaded(); });
        noticeLayout->addWidget(m_noticeLabel, 1);
        noticeLayout->addWidget(loadButton);
        content->addWidget(m_effectNotice);

        // One page per sidebar entry, in the same order (see Page).
        m_pages = new QStackedWidget(central);
        content->addWidget(m_pages, 1);
        connect(m_nav, &QListWidget::currentRowChanged, m_pages, &QStackedWidget::setCurrentIndex);

        // Global Color: what every window without a profile looks like.
        QHBoxLayout *colorHeader = nullptr;
        QVBoxLayout *colorLayout = addPage(tr("Global Color"),
                                           tr("Applies to every window without its own profile."),
                                           &colorHeader);
        m_enabledCheck = new wvswitch::Switch(tr("Enabled"), m_pages);
        m_enabledCheck->setObjectName(QStringLiteral("wvEnabled"));
        m_enabledCheck->setChecked(true);
        // The visible label follows the state; a screen reader already
        // announces checked/unchecked, so its name has to stay the same.
        m_enabledCheck->setAccessibleName(tr("Enabled"));
        // Next to the title instead of spanning a card row.
        m_enabledCheck->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        colorHeader->addWidget(m_enabledCheck, 0, Qt::AlignVCenter);
        m_vibranceCard = createVibranceCard(m_pages, m_slider);
        m_balanceCard = createBalanceCard(m_pages, m_redSlider, m_greenSlider, m_blueSlider);
        colorLayout->addWidget(m_vibranceCard);
        colorLayout->addWidget(m_balanceCard);
        colorLayout->addStretch(1);
        for (QSlider *slider : {m_redSlider, m_greenSlider, m_blueSlider}) {
            connect(slider, &QSlider::valueChanged, this, &TrayWindow::pushRGBGains);
        }

        // App profiles (the counterpart of vibrance-gui's per-game
        // settings): matching windows override the global values. Add/edit
        // opens its own window with the same cards as Global Color.
        QVBoxLayout *profileLayout = addPage(
            tr("App profiles"), tr("Matching windows use these values instead of the global ones."));

        // Empty state: explains what the page is for and gives way to the
        // list as soon as the first profile arrives.
        m_profileStack = new QStackedWidget(m_pages);
        auto *emptyPage = createCard(m_profileStack);
        auto *emptyLayout = new QVBoxLayout(emptyPage);
        emptyLayout->setContentsMargins(16, 16, 16, 16);
        emptyLayout->addStretch(1);
        auto *emptyIcon = new QLabel(emptyPage);
        emptyIcon->setPixmap(QIcon::fromTheme(QStringLiteral("applications-all"),
                                              style()->standardIcon(QStyle::SP_DirOpenIcon))
                                 .pixmap(QSize(48, 48), devicePixelRatioF()));
        emptyLayout->addWidget(emptyIcon, 0, Qt::AlignHCenter);
        emptyLayout->addWidget(createTitle(tr("No profiles yet"), emptyPage, 1.0), 0, Qt::AlignHCenter);
        auto *emptyHint = createHint(
            tr("Add an application below to give it its own vibrance and color balance."), emptyPage);
        emptyHint->setAlignment(Qt::AlignCenter);
        emptyLayout->addWidget(emptyHint);
        emptyLayout->addStretch(1);

        m_profileList = new QListWidget(m_profileStack);
        m_profileList->setObjectName(QStringLiteral("wvProfiles"));
        m_profileDelegate = new ProfileDelegate(m_profileList);
        m_profileList->setItemDelegate(m_profileDelegate);
        m_profileList->setMouseTracking(true); // hover feedback: a click opens the row
        m_profileList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_profileList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        m_profileList->setAccessibleName(tr("App profiles"));
        m_profileList->installEventFilter(this);
        m_profileList->viewport()->installEventFilter(this); // trash can clicks
        m_profileStack->addWidget(emptyPage);
        m_profileStack->addWidget(m_profileList);
        profileLayout->addWidget(m_profileStack, 1);
        updateProfileEmptyState();

        auto *profileButtons = new QHBoxLayout();
        profileButtons->setSpacing(10);
        m_addFocusedButton = new QPushButton(QIcon::fromTheme(QStringLiteral("window")),
                                             tr("Add from last used window"), m_pages);
        m_addFocusedButton->setToolTip(tr("Pre-fill the app ID of the window you focused before this one."));
        m_addButton = new QPushButton(QIcon::fromTheme(QStringLiteral("list-add")), tr("Add app…"), m_pages);
        profileButtons->addWidget(m_addFocusedButton);
        profileButtons->addWidget(m_addButton);
        profileButtons->addStretch(1);
        profileLayout->addLayout(profileButtons);

        // A dialog pushes its values through applyRequested(): the Apply
        // button emits it directly, and OK emits it after asking, when
        // something was edited without applying. Renaming a pattern means
        // remove-old + set-new (the pattern is the rule's identity).
        auto pushDialog = [controller, this](const ProfileDialog &dialog, const QString &originalPattern) {
            const QString pattern = dialog.prefixedPattern();
            const bool paused = m_pausedProfiles.contains(originalPattern, Qt::CaseInsensitive);
            if (!originalPattern.isEmpty() && pattern.compare(originalPattern, Qt::CaseInsensitive) != 0) {
                controller->requestRemoveAppRule(originalPattern);
            }
            controller->requestSetAppRuleFull(pattern, dialog.ruleVibrance(),
                                              dialog.ruleRed(), dialog.ruleGreen(), dialog.ruleBlue());
            if (dialog.hasGainsUi()) {
                controller->requestSetAppRuleName(pattern, dialog.ruleName());
            }
            if (paused) { // a new pattern is a new rule, which starts active
                controller->requestSetAppRulePaused(pattern, true);
            }
        };

        // An empty initial pattern means a blank dialog; existing means the
        // rule is already on the effect.
        auto openProfileDialog = [controller, this, pushDialog](const ProfileValues &initial, bool existing) {
            ProfileDialog dialog(controller->profilesFullApi(), this);
            const QString &pattern = initial.prefixedPattern;
            if (!pattern.isEmpty()) {
                const bool titleKind = pattern.startsWith(QLatin1String("title:"));
                dialog.setFields(titleKind, pattern.mid(titleKind ? 6 : 4), initial.vibrancePercent,
                                 initial.redPercent, initial.greenPercent, initial.bluePercent, initial.displayName);
            }
            // For an existing rule, OK with untouched fields must not re-save
            // (there is nothing new) — only dirty edits matter there.
            dialog.setAppliedOnce(existing);
            // Remember what Apply last committed so a rename-then-Apply
            // replaces its own previous rule instead of orphaning it.
            QString lastApplied = existing ? pattern : QString();
            QObject::connect(&dialog, &ProfileDialog::applyRequested, &dialog,
                             [&dialog, pushDialog, &lastApplied] {
                pushDialog(dialog, lastApplied);
                lastApplied = dialog.prefixedPattern();
                dialog.setAppliedOnce(true);
            });
            QObject::connect(&dialog, &ProfileDialog::removeRequested, &dialog, [controller, &lastApplied] {
                controller->requestRemoveAppRule(lastApplied);
            });
            dialog.exec();
        };

        connect(m_addButton, &QPushButton::clicked, this, [openProfileDialog] {
            openProfileDialog(ProfileValues(), false);
        });
        connect(m_addFocusedButton, &QPushButton::clicked, this, [controller, this, openProfileDialog] {
            // The controller may deliver the reply after this window is gone;
            // QPointer makes the late callback a no-op instead of a UAF.
            QPointer<TrayWindow> self(this);
            controller->requestLastFocusedAppId([self, openProfileDialog](const QString &id) {
                if (!self) {
                    return;
                }
                ProfileValues initial;
                if (!id.isEmpty()) {
                    initial.prefixedPattern = QStringLiteral("app:") + id;
                    initial.vibrancePercent = 125;
                }
                openProfileDialog(initial, false);
            });
        });
        m_openProfile = [openProfileDialog](const QListWidgetItem *item) {
            ProfileValues values;
            if (item && parseProfileEntry(item->data(Qt::UserRole).toString(), values)) {
                openProfileDialog(values, true);
            }
        };
        // itemClicked plus Enter in eventFilter(), not itemActivated: that
        // one fires on a single or a double click depending on the Plasma
        // setting, which would open the editor twice.
        connect(m_profileList, &QListWidget::itemClicked, this,
                [this](QListWidgetItem *item) { m_openProfile(item); });
        connect(controller, &VibranceController::appRulesFromEffect, this, [this](const QStringList &entries) {
            rebuildProfileList(entries);
        });
        connect(controller, &VibranceController::pausedRulesFromEffect, this,
                [this](bool supported, const QStringList &patterns) {
            m_profileDelegate->showSwitch = supported;
            m_pausedProfiles = patterns;
            updatePausedRows();
        });
        // Profiles only exist on the newer effect build; an older one answers
        // UnknownMethod and we hide the page instead of faking success.
        connect(controller, &VibranceController::profilesSupportChanged, this, [this](bool supported) {
            setProfilesPageVisible(supported);
        });
        setProfilesPageVisible(controller->profilesSupported());

        // Configurable global hotkey (KGlobalAccel: persisted by the KDE
        // daemon, editable here and in System Settings → Shortcuts).
        QVBoxLayout *settingsLayout = addPage(tr("Settings"), QString());
        auto *hotkeyCard = createCard(m_pages);
        auto *hotkeyLayout = new QVBoxLayout(hotkeyCard);
        hotkeyLayout->setContentsMargins(16, 12, 16, 12);
        hotkeyLayout->setSpacing(8);
        hotkeyLayout->addWidget(createTitle(tr("Global hotkey"), hotkeyCard, 1.1));
        auto *hotkeyRow = new QHBoxLayout();
        m_shortcutEdit = new QKeySequenceEdit(hotkeyCard);
        m_shortcutEdit->setAccessibleName(tr("Global hotkey"));
        m_shortcutEdit->setKeySequence(controller->toggleShortcut());
        // Compact icon action: the text button was wider than the shortcut
        // field needs. Falls back to a glyph when the icon theme has no
        // "edit-clear", so this never depends on an external asset.
        auto *clearButton = new QToolButton(hotkeyCard);
        clearButton->setProperty("wvClear", true);
        clearButton->setCursor(Qt::PointingHandCursor);
        clearButton->setToolTip(tr("Clear the global hotkey"));
        clearButton->setAccessibleName(tr("Clear global hotkey"));
        const QIcon clearIcon = QIcon::fromTheme(QStringLiteral("edit-clear"));
        if (clearIcon.isNull()) {
            clearButton->setText(QStringLiteral("✕"));
        } else {
            clearButton->setIcon(clearIcon);
        }
        hotkeyRow->addWidget(m_shortcutEdit, 1);
        hotkeyRow->addWidget(clearButton, 0, Qt::AlignVCenter);
        hotkeyLayout->addLayout(hotkeyRow);
        m_shortcutInfo = createHint(QString(), hotkeyCard);
        hotkeyLayout->addWidget(m_shortcutInfo);
        settingsLayout->addWidget(hotkeyCard);

        auto updateConflictLabel = [this](const QKeySequence &seq) {
            if (seq.isEmpty()) {
                m_shortcutInfo->setText(tr("No hotkey set — click the field and press a key combination."));
                return;
            }
            const QString own = KAboutData::applicationData().componentName();
            for (const KGlobalShortcutInfo &other : KGlobalAccel::globalShortcutsByKey(seq)) {
                if (other.componentUniqueName() == own
                    && other.uniqueName() == QLatin1String(s_toggleActionId)) {
                    continue; // our own binding
                }
                m_shortcutInfo->setText(tr("Warning: already used by \"%1\".")
                                            .arg(other.friendlyName().isEmpty()
                                                     ? other.componentFriendlyName()
                                                     : other.friendlyName()));
                return;
            }
            m_shortcutInfo->setText(tr("Shortcut available."));
        };
        updateConflictLabel(m_shortcutEdit->keySequence());

        connect(m_shortcutEdit, &QKeySequenceEdit::keySequenceChanged, this,
                [this, controller, updateConflictLabel](const QKeySequence &seq) {
                    updateConflictLabel(seq);
                    if (m_updatingShortcut) {
                        return;
                    }
                    // Apply and persist right after the capture — no need
                    // to press Enter or leave the field.
                    controller->registerToggleShortcut(seq);
                });
        connect(clearButton, &QToolButton::clicked, this, [controller, this, updateConflictLabel] {
            m_shortcutEdit->clear();
            controller->registerToggleShortcut(QKeySequence());
            updateConflictLabel(QKeySequence());
        });
        // Mirror genuine external edits (e.g. System Settings) — but ignore
        // anything until the startup wipe/apply ran, and the stale push
        // burst the daemon sends on registration (old builds saved Meta+V
        // there). Otherwise that burst would poison our own config.
        connect(KGlobalAccel::self(), &KGlobalAccel::globalShortcutChanged, this,
                [this, controller](QAction *action, const QKeySequence &seq) {
                    if (action != controller->toggleAction() || !controller->shortcutsReady()) {
                        return;
                    }
                    if (seq != controller->toggleShortcut() && !controller->externalChangesAccepted()) {
                        return; // stale daemon state racing our startup apply
                    }
                    m_updatingShortcut = true;
                    m_shortcutEdit->setKeySequence(seq);
                    m_updatingShortcut = false;
                    VibranceController::saveToggleShortcut(seq);
                });

        // Behaviour settings — one switch per option, like Enabled. The
        // switch subclass keeps the QCheckBox semantics (role, Space), so
        // the existing toggled() wiring below is unchanged.
        auto *behaviourCard = createCard(m_pages);
        auto *behaviourLayout = new QVBoxLayout(behaviourCard);
        behaviourLayout->setContentsMargins(16, 12, 16, 12);
        behaviourLayout->setSpacing(12);
        behaviourLayout->addWidget(createTitle(tr("Behaviour"), behaviourCard, 1.1));
        m_startHiddenCheck = new wvswitch::Switch(tr("Open directly to the tray on startup"), behaviourCard);
        m_startHiddenCheck->setChecked(storedStartHidden());
        m_autostartCheck = new wvswitch::Switch(tr("Start with Plasma (autostart)"), behaviourCard);
        m_autostartCheck->setChecked(autostartEnabled());
        m_primaryOnlyCheck = new wvswitch::Switch(tr("Only affect the primary monitor"), behaviourCard);
        // Monitor picker: always visible (when the loaded effect supports
        // choosing the output) but disabled while "primary monitor" mode
        // is off, so toggling the switch never makes the card jump.
        m_primaryOutputRow = new QWidget(behaviourCard);
        auto *outputRowLayout = new QHBoxLayout(m_primaryOutputRow);
        // Align with the switch rows above: the label starts where the
        // switch text starts (its 4 px focus-ring inset) and the combo
        // ends where the switch track ends (its 2 px edge inset).
        outputRowLayout->setContentsMargins(4, 0, 2, 0);
        outputRowLayout->addWidget(new QLabel(tr("Primary monitor:"), m_primaryOutputRow));
        m_primaryOutputCombo = new QComboBox(m_primaryOutputRow);
        m_primaryOutputCombo->addItem(tr("Automatic (first output)"), QString());
        outputRowLayout->addWidget(m_primaryOutputCombo, 1);
        // Initial state; updateOutputRowState() below keeps it in sync
        // with the switch and with the effect's capability.
        m_primaryOutputRow->setVisible(false);
        m_primaryOutputRow->setEnabled(false);
        behaviourLayout->addWidget(m_startHiddenCheck);
        behaviourLayout->addWidget(m_autostartCheck);
        behaviourLayout->addWidget(m_primaryOnlyCheck);
        behaviourLayout->addWidget(m_primaryOutputRow);
        settingsLayout->addWidget(behaviourCard);

        auto *languageCard = createCard(m_pages);
        auto *languageLayout = new QHBoxLayout(languageCard);
        languageLayout->setContentsMargins(16, 12, 16, 12);
        languageLayout->addWidget(createTitle(tr("Language"), languageCard, 1.1), 1);
        m_languageCombo = new QComboBox(languageCard);
        m_languageCombo->setAccessibleName(tr("Language"));
        m_languageCombo->addItem(tr("Same as system"), QString());
        // Each language in its own words, so it can be found from any other.
        m_languageCombo->addItem(QStringLiteral("English"), QStringLiteral("en"));
        m_languageCombo->addItem(QStringLiteral("Português (Brasil)"), QStringLiteral("pt_BR"));
        m_languageCombo->addItem(QStringLiteral("简体中文"), QStringLiteral("zh_CN"));
        m_languageCombo->setCurrentIndex(qMax(0, m_languageCombo->findData(storedLanguage())));
        languageLayout->addWidget(m_languageCombo);
        settingsLayout->addWidget(languageCard);
        connect(m_languageCombo, &QComboBox::activated, this, [this](int index) {
            const QString language = m_languageCombo->itemData(index).toString();
            if (language != storedLanguage()) {
                saveLanguage(language);
                QCoreApplication::exit(kRestartExitCode);
            }
        });
        settingsLayout->addStretch(1);

        connect(m_startHiddenCheck, &QCheckBox::toggled, this, [](bool hidden) {
            saveStartHidden(hidden);
        });
        connect(m_autostartCheck, &QCheckBox::toggled, this, [this](bool on) {
            setAutostartEnabled(on);
            Q_EMIT autostartChanged(on);
        });
        connect(m_primaryOnlyCheck, &QCheckBox::toggled, this, [controller, this](bool on) {
            updateOutputRowState();
            if (!m_updatingFromEffect) {
                controller->requestPrimaryOnly(on);
            }
        });
        // activated() fires only for user choices — programmatic rebuilds
        // never push back to the effect.
        connect(m_primaryOutputCombo, &QComboBox::activated, this, [controller, this](int index) {
            controller->requestSetPrimaryOutput(m_primaryOutputCombo->itemData(index).toString());
        });
        connect(controller, &VibranceController::primaryOutputStateFromEffect, this,
                [controller, this](bool supported, const QString &name) {
            updateOutputRowState();
            if (supported) {
                controller->requestScreenList(name); // combo rebuilt on screenListFromEffect
            }
        });
        connect(controller, &VibranceController::screenListFromEffect, this,
                [this](const QString &name, const QStringList &screens) {
            {
                m_primaryOutputCombo->clear();
                m_primaryOutputCombo->addItem(tr("Automatic (first output)"), QString());
                for (const QString &entry : screens) {
                    const int sep = entry.indexOf(QLatin1Char('|'));
                    const QString outputName = sep < 0 ? entry : entry.left(sep);
                    const QString desc = sep < 0 ? QString() : entry.mid(sep + 1);
                    m_primaryOutputCombo->addItem(desc.isEmpty() ? outputName
                                                                 : QStringLiteral("%1 — %2").arg(outputName, desc),
                                                  outputName);
                }
                const int idx = m_primaryOutputCombo->findData(name);
                m_primaryOutputCombo->setCurrentIndex(idx < 0 ? 0 : idx);
            }
            updateOutputRowState();
        });
        connect(controller, &VibranceController::primaryOnlyFromEffect, this, [this](bool on) {
            m_updatingFromEffect = true;
            m_primaryOnlyCheck->setChecked(on);
            m_updatingFromEffect = false;
        });

        setCentralWidget(central);
        resize(sizeHint().expandedTo(QSize(780, 520)));
        m_nav->setCurrentRow(ColorPage);

        connect(m_slider, &QSlider::valueChanged, this, [controller, this](int percent) {
            if (!m_updatingFromEffect) {
                controller->requestVibrancePercent(percent);
            }
        });
        connect(m_enabledCheck, &QCheckBox::toggled, this, [controller, this](bool enabled) {
            updateStatus();
            if (!m_updatingFromEffect) {
                controller->requestVibranceEnabled(enabled);
            }
        });
        connect(controller, &VibranceController::vibranceFromEffect, this, [this](double value) {
            m_updatingFromEffect = true;
            setPercent(static_cast<int>(qRound(value * 100.0)));
            m_updatingFromEffect = false;
        });
        connect(controller, &VibranceController::enabledFromEffect, this, [this](bool enabled) {
            m_updatingFromEffect = true;
            m_enabledCheck->setChecked(enabled);
            m_updatingFromEffect = false;
        });
        connect(controller, &VibranceController::rgbGainsFromEffect, this, [this](double red, double green, double blue) {
            m_updatingRGB = true;
            setGains(static_cast<int>(qRound(red * 100.0)),
                     static_cast<int>(qRound(green * 100.0)),
                     static_cast<int>(qRound(blue * 100.0)));
            m_updatingRGB = false;
        });
        connect(controller, &VibranceController::availableChanged, this, [this](bool available) {
            showEffectState(available);
        });

        connect(controller, &VibranceController::effectLoadRefused, this, [this] {
            m_noticeLabel->setText(tr("KWin refused to load the effect. After a KWin update, install the matching "
                                      "Way Vibrance package (or rebuild it), then log out and back in. "
                                      "OpenGL compositing is required."));
        });

        m_controller = controller;
        showEffectState(controller->effectAvailable());

        // Sync every control with the effect's real state now that all of
        // our connections exist (earlier state pushes may have gone unheard).
        controller->refreshState();
    }

protected:
    bool event(QEvent *event) override
    {
        // Plasma can switch the colour scheme at runtime (day/night). Rebuild
        // the single application sheet instead of leaving cards, borders and
        // reset buttons with the palette they were created with.
        if (event->type() == QEvent::ApplicationPaletteChange && !m_applyingStyle) {
            m_applyingStyle = true;
            qApp->setStyleSheet(wvstyle::buildAppStyle(qApp->palette()));
            m_applyingStyle = false;
        }
        return QMainWindow::event(event);
    }

    bool eventFilter(QObject *watched, QEvent *event) override
    {
        // Keyboard access to what a click (open) and the editor's "Remove
        // profile" button do.
        if (watched == m_profileList && event->type() == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent *>(event)->key();
            if ((key == Qt::Key_Return || key == Qt::Key_Enter) && m_profileList->currentItem()) {
                m_openProfile(m_profileList->currentItem());
                return true;
            }
            if (key == Qt::Key_Space && m_profileDelegate->showSwitch && m_profileList->currentItem()) {
                toggleProfilePaused(m_profileList->currentItem());
                return true;
            }
            if (key == Qt::Key_Delete) {
                confirmRemoveProfile(m_profileList->currentItem());
                return true;
            }
        }
        if (m_profileList && watched == m_profileList->viewport() && rowControlEvent(event)) {
            return true;
        }
        return QMainWindow::eventFilter(watched, event);
    }

private:
    /** Sidebar rows and stacked pages share this order. */
    enum Page { ColorPage, ProfilesPage, SettingsPage };

    QWidget *createSidebar(QWidget *parent)
    {
        auto *sidebar = new QWidget(parent);
        sidebar->setObjectName(QStringLiteral("wvSidebar"));
        sidebar->setAttribute(Qt::WA_StyledBackground);
        auto *layout = new QVBoxLayout(sidebar);
        layout->setContentsMargins(8, 10, 8, 8);
        layout->setSpacing(6);

        m_nav = new NavList(sidebar);
        m_nav->setAccessibleName(tr("Sections"));
        new QListWidgetItem(QIcon::fromTheme(QStringLiteral("preferences-desktop-color")),
                            tr("Global Color"), m_nav);
        new QListWidgetItem(QIcon::fromTheme(QStringLiteral("applications-all")),
                            tr("App profiles"), m_nav);
        new QListWidgetItem(QIcon::fromTheme(QStringLiteral("configure")), tr("Settings"), m_nav);
        layout->addWidget(m_nav, 1, Qt::AlignHCenter);

        auto *line = new QFrame(sidebar);
        line->setProperty("wvLine", true);
        line->setFixedHeight(1);
        layout->addWidget(line);

        // About and update checking (the tray context menu exposes the same
        // two actions when the window is hidden).
        auto *menuButton = new QToolButton(sidebar);
        menuButton->setProperty("wvClear", true);
        menuButton->setCursor(Qt::PointingHandCursor);
        menuButton->setPopupMode(QToolButton::InstantPopup);
        menuButton->setToolTip(tr("Menu"));
        menuButton->setAccessibleName(tr("Menu"));
        const QIcon menuIcon = QIcon::fromTheme(QStringLiteral("application-menu"));
        if (menuIcon.isNull()) {
            menuButton->setText(QStringLiteral("☰"));
        } else {
            menuButton->setIcon(menuIcon);
        }
        auto *menu = new QMenu(menuButton);
        menu->addAction(QIcon::fromTheme(QStringLiteral("help-about")),
                        tr("About Way Vibrance"), this, &TrayWindow::showAbout);
        menu->addAction(QIcon::fromTheme(QStringLiteral("system-software-update")),
                        tr("Check for Updates…"), this, &TrayWindow::checkForUpdates);
        menuButton->setMenu(menu);

        m_statusDot = new QLabel(QStringLiteral("●"), sidebar);
        m_statusLabel = new QLabel(sidebar);
        m_statusLabel->setObjectName(QStringLiteral("wvStatus"));
        auto *footer = new QHBoxLayout();
        footer->setContentsMargins(8, 0, 0, 0);
        footer->setSpacing(6);
        footer->addWidget(m_statusDot);
        footer->addWidget(m_statusLabel, 1);
        footer->addWidget(menuButton);
        layout->addLayout(footer);
        return sidebar;
    }

    /** Adds a titled page; @p header receives the title row when asked for. */
    QVBoxLayout *addPage(const QString &title, const QString &description,
                         QHBoxLayout **header = nullptr)
    {
        auto *page = new QWidget(m_pages);
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(16);
        auto *titleRow = new QHBoxLayout();
        titleRow->setSpacing(12);
        auto *titles = new QVBoxLayout();
        titles->setSpacing(2);
        titles->addWidget(createTitle(title, page, 1.5));
        if (!description.isEmpty()) {
            titles->addWidget(createHint(description, page));
        }
        titleRow->addLayout(titles, 1);
        layout->addLayout(titleRow);
        if (header) {
            *header = titleRow;
        }
        m_pages->addWidget(page);
        return layout;
    }

    void setProfilesPageVisible(bool visible)
    {
        if (!visible && m_nav->currentRow() == ProfilesPage) {
            m_nav->setCurrentRow(ColorPage);
        }
        m_nav->item(ProfilesPage)->setHidden(!visible);
    }

    /** Sidebar footer and switch label: loaded in KWin and switched on? */
    void updateStatus()
    {
        const bool on = m_enabledCheck->isChecked();
        m_enabledCheck->setText(on ? tr("Enabled") : tr("Disabled"));
        for (QSlider *slider : {m_slider, m_redSlider, m_greenSlider, m_blueSlider}) {
            static_cast<wvslider::PaintedSlider *>(slider)->setFaded(!on);
        }
        if (!m_effectAvailable) {
            m_statusLabel->setText(tr("Effect not loaded"));
        } else {
            m_statusLabel->setText(on ? tr("Effect active") : tr("Effect off"));
        }
        m_statusDot->setProperty("wvState", !m_effectAvailable ? QStringLiteral("missing")
                                     : on                      ? QStringLiteral("on")
                                                               : QStringLiteral("off"));
        // The sheet selects on that property, which needs a new polish.
        m_statusDot->style()->unpolish(m_statusDot);
        m_statusDot->style()->polish(m_statusDot);
        Q_EMIT statusChanged();
    }

    void showEffectState(bool available)
    {
        m_effectAvailable = available;
        updateStatus();
        m_noticeLabel->setText(tr("The effect is not loaded in KWin."));
        m_effectNotice->setVisible(!available);
        setEffectControlsEnabled(available);
    }

    /** Parts of a profile row that act on their own instead of opening it. */
    enum class RowControl { None, Trash, Switch };

    /** The control at @p pos, and its row in @p item (null without one). */
    RowControl rowControlAt(const QPoint &pos, QListWidgetItem *&item) const
    {
        item = m_profileList->isEnabled() ? m_profileList->itemAt(pos) : nullptr;
        if (item) {
            const Qt::LayoutDirection direction = m_profileList->layoutDirection();
            const QRect row = m_profileList->visualItemRect(item);
            if (ProfileDelegate::trashRect(direction, row).contains(pos)) {
                return RowControl::Trash;
            }
            if (m_profileDelegate->showSwitch
                && ProfileDelegate::switchRect(direction, row).contains(pos)) {
                return RowControl::Switch;
            }
        }
        item = nullptr;
        return RowControl::None;
    }

    /**
     * Mouse handling of the trash cans and switches, ahead of the list: a
     * press on one must neither select the row nor open the editor.
     */
    bool rowControlEvent(QEvent *event)
    {
        const auto setHot = [this](int row) {
            if (m_profileDelegate->hotTrashRow != row) {
                m_profileDelegate->hotTrashRow = row;
                m_profileList->viewport()->update();
            }
        };
        QListWidgetItem *item = nullptr;

        switch (event->type()) {
        case QEvent::MouseMove: {
            const RowControl control =
                rowControlAt(static_cast<QMouseEvent *>(event)->position().toPoint(), item);
            setHot(control == RowControl::Trash ? m_profileList->row(item) : -1);
            return false;
        }
        case QEvent::Leave:
            setHot(-1);
            return false;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick: {
            auto *mouse = static_cast<QMouseEvent *>(event);
            m_pressedControl = mouse->button() == Qt::LeftButton
                ? rowControlAt(mouse->position().toPoint(), item)
                : RowControl::None;
            m_pressedRow = item ? m_profileList->row(item) : -1;
            return m_pressedControl != RowControl::None;
        }
        case QEvent::MouseButtonRelease: {
            if (m_pressedControl == RowControl::None) {
                return false;
            }
            const RowControl pressed = std::exchange(m_pressedControl, RowControl::None);
            const RowControl released =
                rowControlAt(static_cast<QMouseEvent *>(event)->position().toPoint(), item);
            if (released == pressed && m_profileList->row(item) == m_pressedRow) {
                if (pressed == RowControl::Trash) {
                    confirmRemoveProfile(item);
                } else {
                    toggleProfilePaused(item);
                }
            }
            return true;
        }
        case QEvent::ToolTip: {
            auto *help = static_cast<QHelpEvent *>(event);
            const RowControl control = rowControlAt(help->pos(), item);
            if (control == RowControl::None) {
                return false;
            }
            const QString text = control == RowControl::Trash ? tr("Remove profile")
                : item->data(ProfileDelegate::PausedRole).toBool() ? tr("Resume profile")
                                                                   : tr("Pause profile");
            QToolTip::showText(help->globalPos(), text, m_profileList->viewport());
            return true;
        }
        default:
            return false;
        }
    }

    /** Asks first: there is no undo, and the trash can sits next to "edit". */
    void confirmRemoveProfile(const QListWidgetItem *item)
    {
        ProfileValues values;
        if (!item || !parseProfileEntry(item->data(Qt::UserRole).toString(), values)) {
            return;
        }
        // Copied up front: the list may be rebuilt while the question is open.
        const QString pattern = values.prefixedPattern;
        auto *box = new QMessageBox(QMessageBox::Question, tr("Remove profile"),
                                    tr("Remove the profile \"%1\"?")
                                        .arg(item->data(ProfileDelegate::NameRole).toString()),
                                    QMessageBox::Cancel, this);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->setTextFormat(Qt::PlainText); // names come from outside the app
        QPushButton *remove = box->addButton(tr("Remove"), QMessageBox::DestructiveRole);
        connect(remove, &QPushButton::clicked, this,
                [this, pattern] { m_controller->requestRemoveAppRule(pattern); });
        box->setDefaultButton(QMessageBox::Cancel);
        box->open();
    }

    void toggleProfilePaused(const QListWidgetItem *item)
    {
        m_controller->requestSetAppRulePaused(item->data(ProfileDelegate::PatternRole).toString(),
                                              !item->data(ProfileDelegate::PausedRole).toBool());
    }

    /** Applies m_pausedProfiles to the rows; it arrives apart from them. */
    void updatePausedRows()
    {
        const bool supported = m_profileDelegate->showSwitch;
        for (int row = 0; row < m_profileList->count(); ++row) {
            QListWidgetItem *item = m_profileList->item(row);
            const bool paused = supported
                && m_pausedProfiles.contains(item->data(ProfileDelegate::PatternRole).toString(),
                                             Qt::CaseInsensitive);
            const QString spoken = item->data(ProfileDelegate::SpokenRole).toString();
            item->setData(ProfileDelegate::PausedRole, paused);
            item->setText(paused ? tr("%1, paused").arg(spoken) : spoken);
            item->setToolTip(supported
                                 ? tr("Click to edit. Press Space to pause or resume, Delete to remove.")
                                 : tr("Click to edit. Press Delete to remove."));
        }
        m_profileList->viewport()->update();
    }

    void updateProfileEmptyState()
    {
        if (!m_profileStack) {
            return;
        }
        m_profileStack->setCurrentIndex(m_profileList->count() == 0 ? 0 : 1);
        m_nav->item(ProfilesPage)->setData(NavDelegate::CountRole, m_profileList->count());
    }

    void setEffectControlsEnabled(bool enabled)
    {
        m_enabledCheck->setEnabled(enabled);
        m_vibranceCard->setEnabled(enabled);
        m_balanceCard->setEnabled(enabled);
        m_primaryOnlyCheck->setEnabled(enabled);
        m_primaryOutputRow->setEnabled(enabled && m_primaryOnlyCheck->isChecked());
        m_profileList->setEnabled(enabled);
        m_addFocusedButton->setEnabled(enabled);
        m_addButton->setEnabled(enabled);
    }

    void setPercent(int percent)
    {
        m_slider->setValue(qBound(kMinPercent, percent, kMaxPercent));
    }

    void setGains(int red, int green, int blue)
    {
        m_redSlider->setValue(qBound(kRgbMinPercent, red, kRgbMaxPercent));
        m_greenSlider->setValue(qBound(kRgbMinPercent, green, kRgbMaxPercent));
        m_blueSlider->setValue(qBound(kRgbMinPercent, blue, kRgbMaxPercent));
    }

    void pushRGBGains()
    {
        if (m_updatingRGB) {
            return;
        }
        m_controller->requestRGBGains(m_redSlider->value() / 100.0,
                                      m_greenSlider->value() / 100.0,
                                      m_blueSlider->value() / 100.0);
    }

    // The picker row stays put (no layout jump when the switch flips):
    // it is visible whenever the effect supports choosing the output, and
    // disabled — faded label and combo — while the mode itself is off.
    void updateOutputRowState()
    {
        const bool supported = m_controller && m_controller->primaryOutputSupported();
        m_primaryOutputRow->setVisible(supported);
        m_primaryOutputRow->setEnabled(supported && m_primaryOnlyCheck->isChecked());
    }

    void rebuildProfileList(const QStringList &entries)
    {
        if (entries == m_profileEntries) {
            return; // echo of what we already show: keep the user's place
        }
        const int previousRow = m_profileList->currentRow();
        m_profileEntries = entries;
        m_profileList->clear();
        for (const QString &entry : entries) {
            ProfileValues values;
            if (!parseProfileEntry(entry, values)) {
                continue;
            }
            // The custom display name wins over the derived friendly one;
            // it is cosmetic — matching always keeps using the pattern.
            const QString name = values.displayName.isEmpty()
                ? friendlyAppName(values.prefixedPattern)
                : values.displayName;
            QString detail = values.prefixedPattern;
            if (detail.startsWith(QLatin1String("app:"))) {
                detail.remove(0, 4);
            }
            if (values.hasGains) {
                detail = tr("%1, RGB %2/%3/%4")
                             .arg(detail, QString::number(values.redPercent),
                                  QString::number(values.greenPercent),
                                  QString::number(values.bluePercent));
            }
            // The text is what a screen reader announces; the delegate paints
            // the row from the separate roles.
            auto *item = new QListWidgetItem(
                QStringLiteral("%1, %2%, %3").arg(name, QString::number(values.vibrancePercent), detail),
                m_profileList);
            item->setIcon(profileIcon(values.prefixedPattern));
            item->setData(ProfileDelegate::PatternRole, values.prefixedPattern);
            item->setData(ProfileDelegate::SpokenRole, item->text());
            item->setData(ProfileDelegate::NameRole, name);
            item->setData(ProfileDelegate::DetailRole, detail);
            item->setData(ProfileDelegate::PercentRole, values.vibrancePercent);
            // Rows are bound to their own serialized entry: unparseable
            // entries are skipped above, so indexing m_profileEntries by row
            // would shift every later profile once one is rejected.
            item->setData(Qt::UserRole, entry);
        }
        updatePausedRows();
        if (previousRow >= 0 && previousRow < m_profileList->count()) {
            m_profileList->setCurrentRow(previousRow);
        }
        updateProfileEmptyState();
    }

    VibranceController *m_controller = nullptr;
    QSlider *m_slider = nullptr;
    QSlider *m_redSlider = nullptr;
    QSlider *m_greenSlider = nullptr;
    QSlider *m_blueSlider = nullptr;
    NavList *m_nav = nullptr;
    QStackedWidget *m_pages = nullptr;
    QFrame *m_effectNotice = nullptr;
    QLabel *m_noticeLabel = nullptr;
    QFrame *m_vibranceCard = nullptr;
    QFrame *m_balanceCard = nullptr;
    QPushButton *m_addFocusedButton = nullptr;
    QPushButton *m_addButton = nullptr;
    std::function<void(const QListWidgetItem *)> m_openProfile;
    QStackedWidget *m_profileStack = nullptr;
    QListWidget *m_profileList = nullptr;
    ProfileDelegate *m_profileDelegate = nullptr;
    RowControl m_pressedControl = RowControl::None;
    int m_pressedRow = -1;
    QStringList m_profileEntries;
    QStringList m_pausedProfiles; // prefixed patterns

public:
    /** Loaded in KWin and switched on: the screen shows the chosen values. */
    bool effectActive() const { return m_effectAvailable && m_enabledCheck->isChecked(); }
    QString statusText() const { return m_statusLabel->text(); }

    void setAutostartChecked(bool on)
    {
        if (m_autostartCheck) {
            m_autostartCheck->setChecked(on);
        }
    }

    void showSettings()
    {
        m_nav->setCurrentRow(SettingsPage);
        show();
    }

    void showAbout()
    {
        auto *dialog = new QDialog(this);
        dialog->setWindowTitle(tr("About Way Vibrance"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setModal(true);

        auto *layout = new QVBoxLayout(dialog);
        layout->setSpacing(12);

        auto *title = new QLabel(QStringLiteral("<b>Way Vibrance</b> %1").arg(
                                     QStringLiteral(WAVERBANCE_VERSION)),
                                 dialog);
        title->setTextFormat(Qt::RichText);
        QFont titleFont = title->font();
        // Style sheets may define fonts in pixels (pointSizeF() == -1); only
        // scale what actually exists so we never pass a negative size.
        if (titleFont.pointSizeF() > 0.0) {
            titleFont.setPointSizeF(titleFont.pointSizeF() * 1.3);
        } else if (titleFont.pixelSize() > 0) {
            titleFont.setPixelSize(qRound(titleFont.pixelSize() * 1.3));
        }
        title->setFont(titleFont);
        auto *logo = new QLabel(dialog);
        logo->setObjectName(QStringLiteral("wvLogo"));
        logo->setPixmap(appIcon().pixmap(QSize(48, 48), devicePixelRatioF()));
        auto *heading = new QHBoxLayout();
        heading->setSpacing(12);
        heading->addWidget(logo);
        heading->addWidget(title, 1);
        layout->addLayout(heading);

        auto *description = new QLabel(
            tr("System-wide vibrance and per-channel RGB control for KDE "
               "Plasma on Wayland.<br><br>"
               "A KWin effect plus a tray controller, talking to each other "
               "over D-Bus for flicker-free live adjustments.<br><br>"
               "<a href=\"https://github.com/Machad3x/way-vibrance\">"
               "github.com/Machad3x/way-vibrance</a>"),
            dialog);
        description->setWordWrap(true);
        description->setTextFormat(Qt::RichText);
        description->setOpenExternalLinks(true);
        // Dialogs do not reserve the height of wrapped text by themselves,
        // which cut off the last lines, link included.
        constexpr int kTextWidth = 380;
        description->setMinimumSize(kTextWidth, description->heightForWidth(kTextWidth));
        layout->addWidget(description);

        auto *license = new QLabel(tr("Licensed under the GPL-2.0-or-later."), dialog);
        license->setProperty("wvHint", true);
        layout->addWidget(license);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        layout->addWidget(buttons);

        dialog->open();
    }

    void checkForUpdates()
    {
        const QString currentVersion = QStringLiteral(WAVERBANCE_VERSION);

        auto *dialog = new QDialog(this);
        dialog->setWindowTitle(tr("Check for Updates"));
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setModal(true);
        dialog->setMinimumWidth(360);

        auto *layout = new QVBoxLayout(dialog);
        layout->setSpacing(10);

        auto *status = new QLabel(tr("Contacting GitHub…"), dialog);
        status->setWordWrap(true);
        status->setTextFormat(Qt::RichText);
        status->setOpenExternalLinks(true);
        layout->addWidget(status);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, dialog);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        layout->addWidget(buttons);

        // The manager is parented to the dialog, so both die together if the
        // user closes the dialog mid-request.
        auto *manager = new QNetworkAccessManager(dialog);
        QNetworkRequest request(
            QUrl(QStringLiteral("https://api.github.com/repos/Machad3x/way-vibrance/releases/latest")));
        request.setRawHeader("User-Agent", "WayVibrance/" WAVERBANCE_VERSION);
        request.setRawHeader("Accept", "application/vnd.github+json");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                             QNetworkRequest::NoLessSafeRedirectPolicy);

        QNetworkReply *reply = manager->get(request);
        connect(reply, &QNetworkReply::finished, dialog, [reply, status, currentVersion]() {
            reply->deleteLater();
            if (reply->error() != QNetworkReply::NoError) {
                status->setText(tr("Could not reach GitHub: %1")
                                    .arg(reply->errorString().toHtmlEscaped()));
                return;
            }

            QJsonParseError parseError{};
            const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll(), &parseError);
            if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
                status->setText(tr("GitHub returned an unexpected response."));
                return;
            }

            const QJsonObject release = doc.object();
            const QString latestVersion = release.value(QLatin1String("tag_name")).toString();
            QString releaseUrl = release.value(QLatin1String("html_url")).toString();
            if (releaseUrl.isEmpty()) {
                releaseUrl = QStringLiteral("https://github.com/Machad3x/way-vibrance/releases/latest");
            }
            if (latestVersion.isEmpty()) {
                status->setText(tr("GitHub did not report a release tag."));
                return;
            }

            if (wvversion::compare(latestVersion, currentVersion) <= 0) {
                status->setText(tr("You are running the latest version (%1).")
                                    .arg(currentVersion));
                return;
            }

            status->setText(
                tr("<b>A newer version is available: %1</b><br><br>"
                   "You are running %2.<br><br>"
                   "Download the package for your system from the release page "
                   "(or rebuild from source), then log out and back in:<br>"
                   "<a href=\"%3\">%3</a>")
                    .arg(latestVersion.toHtmlEscaped(),
                         currentVersion,
                         releaseUrl.toHtmlEscaped()));
        });

        dialog->open();
    }

Q_SIGNALS:
    void autostartChanged(bool enabled);
    /** effectActive() or statusText() may have changed. */
    void statusChanged();

private:
    static constexpr int kMaxContentWidth = 860;

    QLabel *m_statusDot = nullptr;
    QLabel *m_statusLabel = nullptr;
    wvswitch::Switch *m_enabledCheck = nullptr;
    wvswitch::Switch *m_startHiddenCheck = nullptr;
    wvswitch::Switch *m_autostartCheck = nullptr;
    wvswitch::Switch *m_primaryOnlyCheck = nullptr;
    QWidget *m_primaryOutputRow = nullptr;
    QComboBox *m_primaryOutputCombo = nullptr;
    QComboBox *m_languageCombo = nullptr;
    QKeySequenceEdit *m_shortcutEdit = nullptr;
    QLabel *m_shortcutInfo = nullptr;
    bool m_effectAvailable = false;
    bool m_updatingFromEffect = false;
    bool m_updatingRGB = false;
    bool m_updatingShortcut = false;
    bool m_applyingStyle = false;
};

static QString autostartFilePath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath(QStringLiteral("autostart/org.kde.wayvibrance-tray.desktop"));
}

static QString legacyAutostartFilePath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath(QStringLiteral("autostart/wayvibrance.desktop"));
}

static void setAutostartEnabled(bool enabled);

/** Entries written before the app had its own icon keep the old one. */
static void updateAutostartIcon(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return;
    }
    QByteArray entry = file.readAll();
    file.close();
    if (!entry.contains("\nIcon=preferences-desktop-color\n")) {
        return;
    }
    entry.replace("\nIcon=preferences-desktop-color\n", "\nIcon=wayvibrance\n");
    QSaveFile updated(path); // the rest of the entry may carry user edits
    if (updated.open(QIODevice::WriteOnly) && updated.write(entry) == entry.size()) {
        updated.commit();
    }
}

static bool autostartEnabled()
{
    // Migrate the entry from the old file name (and the old icon-less stub)
    // on the fly: any legacy file means "enabled", and we regenerate a
    // complete entry under the new name.
    if (QFile::exists(autostartFilePath())) {
        updateAutostartIcon(autostartFilePath());
        return true;
    }
    if (QFile::exists(legacyAutostartFilePath())) {
        QFile::remove(legacyAutostartFilePath());
        setAutostartEnabled(true);
        return true;
    }
    return false;
}

static void setAutostartEnabled(bool enabled)
{
    const QString target = autostartFilePath();
    if (!enabled) {
        QFile::remove(target);
        QFile::remove(legacyAutostartFilePath());
        return;
    }
    QDir().mkpath(QFileInfo(target).absolutePath());

    // Prefer the installed desktop entry: Plasma's Autostart settings then
    // show the full record — name, icon, comment — like any other app.
    const QString installed = QStandardPaths::locate(
        QStandardPaths::ApplicationsLocation, QStringLiteral("org.kde.wayvibrance-tray.desktop"));
    QFile::remove(target);
    if (!installed.isEmpty() && QFile::copy(installed, target)) {
        return;
    }

    // Fallback (running straight from the build tree, app file missing).
    QFile file(target);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write("[Desktop Entry]\n"
                   "Type=Application\n"
                   "Name=Way Vibrance\n"
                   "Exec=wayvibrance-tray\n"
                   "Icon=wayvibrance\n"
                   "X-GNOME-Autostart-enabled=true\n");
    }
}

// "Open directly to the tray": when true, launching the app does not show
// the window; the tray icon (left click) is the entry point.
static bool storedStartHidden()
{
    auto config = KSharedConfig::openConfig(QStringLiteral("wayvibrancerc"));
    return config->group(QStringLiteral("General")).readEntry("StartHidden", false);
}

static void saveStartHidden(bool hidden)
{
    auto config = KSharedConfig::openConfig(QStringLiteral("wayvibrancerc"));
    KConfigGroup group(config, QStringLiteral("General"));
    group.writeEntry("StartHidden", hidden);
    config->sync();
}

/** Interface language: a wvi18n::languageChoices() value, or empty for the system's. */
static QString storedLanguage()
{
    auto config = KSharedConfig::openConfig(QStringLiteral("wayvibrancerc"));
    return config->group(QStringLiteral("General")).readEntry("Language", QString());
}

static void saveLanguage(const QString &language)
{
    auto config = KSharedConfig::openConfig(QStringLiteral("wayvibrancerc"));
    KConfigGroup group(config, QStringLiteral("General"));
    if (language.isEmpty()) {
        group.deleteEntry("Language");
    } else {
        group.writeEntry("Language", language);
    }
    config->sync();
}

int main(int argc, char *argv[])
{
    // Plasma's own plugins translate dialogs from LANGUAGE, read when the
    // application is created, so a chosen language has to be there first.
    const QString language = storedLanguage();
    const bool hadLanguageEnv = qEnvironmentVariableIsSet("LANGUAGE");
    const QByteArray languageEnv = qgetenv("LANGUAGE");
    if (wvi18n::languageChoices().contains(language)) {
        qputenv("LANGUAGE", language.toUtf8());
    }

    QApplication app(argc, argv);
    // One consistent identity everywhere (D-Bus service, Wayland app_id,
    // portal lookup, KGlobalAccel component): org.kde.wayvibrance-tray.
    QApplication::setApplicationName(QStringLiteral("org.kde.wayvibrance-tray"));
    QApplication::setOrganizationName(QStringLiteral("wayvibrance"));
    QApplication::setApplicationDisplayName(QStringLiteral("Way Vibrance"));
    QApplication::setQuitOnLastWindowClosed(false);
    QApplication::setWindowIcon(appIcon());

    // Before any widget exists: tr() is evaluated once, at construction.
    wvi18n::installTranslators(&app, language);

    // One palette-derived sheet for the tray window and the profile dialog.
    // Applied before any widget exists so the first polish is already themed.
    qApp->setStyleSheet(wvstyle::buildAppStyle(qApp->palette()));

    KAboutData about(QStringLiteral("org.kde.wayvibrance-tray"),
                     QStringLiteral("Way Vibrance"),
                     QStringLiteral(WAVERBANCE_VERSION),
                     QObject::tr("System-wide vibrance and per-channel RGB control for KDE Plasma on Wayland"),
                     KAboutLicense::GPL);
    about.setDesktopFileName(QStringLiteral("org.kde.wayvibrance-tray"));
    KAboutData::setApplicationData(about);

    // Single instance + D-Bus registration under the component name, which
    // is how the KGlobalAccel daemon reaches us when the hotkey fires.
    KDBusService dbusService(KDBusService::Unique);

    VibranceController controller;

    // Our config (loaded by the controller constructor) is the source of
    // truth. Wipe any stale daemon state for our action and (re)apply it
    // once the event loop is running — before that, the Component D-Bus
    // adaptor is not served yet and the daemon answers nothing useful.
    QTimer::singleShot(0, &controller, &VibranceController::applyStartupShortcut);

    TrayWindow window(&controller);

    auto *icon = new QSystemTrayIcon(trayIcon(window.effectActive()), &app);
    auto *menu = new QMenu(&window);

    auto *openAction = menu->addAction(appIcon(), QObject::tr("Open Way Vibrance…"));
    const auto showWindow = [&window] {
        window.show();
        window.raise();
        window.activateWindow();
    };
    QObject::connect(openAction, &QAction::triggered, &window, showWindow);
    // Launching the app again while it runs must bring the window back.
    QObject::connect(&dbusService, &KDBusService::activateRequested, &window, showWindow);

    menu->addSeparator();
    auto *enabledAction = menu->addAction(QObject::tr("Enabled"));
    enabledAction->setCheckable(true);
    enabledAction->setChecked(true);
    // Guard: ignore toggles while the effect attachment is in flight to
    // prevent race conditions in the D-Bus service registration/unregistration.
    QObject::connect(enabledAction, &QAction::toggled, &controller, [&controller](bool enabled) {
        if (!controller.effectAvailable()) return;
        controller.requestVibranceEnabled(enabled);
    });
    QObject::connect(&controller, &VibranceController::enabledFromEffect, enabledAction, &QAction::setChecked);
    QObject::connect(&controller, &VibranceController::availableChanged, enabledAction,
                     [enabledAction](bool available) { enabledAction->setEnabled(available); });
    enabledAction->setEnabled(controller.effectAvailable());

    menu->addSeparator();
    for (int percent : wvslider::kPresetValues) {
        auto *action = menu->addAction(QObject::tr("Set %1%").arg(percent));
        QObject::connect(action, &QAction::triggered, &controller, [percent, &controller] {
            controller.ensureEffectLoaded();
            controller.requestVibrancePercent(percent);
        });
    }

    menu->addSeparator();
    auto *autostartAction = menu->addAction(QObject::tr("Start with Plasma"));
    autostartAction->setCheckable(true);
    autostartAction->setChecked(autostartEnabled());
    QObject::connect(autostartAction, &QAction::toggled, [&window](bool enabled) {
        setAutostartEnabled(enabled);
        window.setAutostartChecked(enabled); // keep the window checkbox in sync
    });
    QObject::connect(&window, &TrayWindow::autostartChanged, autostartAction, &QAction::setChecked);

    menu->addSeparator();
    auto *aboutAction = menu->addAction(QIcon::fromTheme(QStringLiteral("help-about")),
                                        QObject::tr("About Way Vibrance"));
    QObject::connect(aboutAction, &QAction::triggered, &window, &TrayWindow::showAbout);
    auto *updateAction = menu->addAction(QIcon::fromTheme(QStringLiteral("system-software-update")),
                                         QObject::tr("Check for Updates…"));
    QObject::connect(updateAction, &QAction::triggered, &window, &TrayWindow::checkForUpdates);

    menu->addSeparator();
    auto *quitAction = menu->addAction(QIcon::fromTheme(QStringLiteral("application-exit")), QObject::tr("Quit"));
    QObject::connect(quitAction, &QAction::triggered, &app, &QApplication::quit);

    // Icon and tooltip tell whether the effect is on without opening the
    // window; the tooltip says it in words, not by colour alone.
    int trayPercent = -1; // unknown until the effect answers
    const auto updateToolTip = [icon, &window, &trayPercent] {
        QString text = QStringLiteral("Way Vibrance");
        if (!window.effectActive()) {
            text += QStringLiteral(" — ") + window.statusText();
        } else if (trayPercent >= 0) {
            text += QStringLiteral(" — %1%").arg(trayPercent);
        }
        icon->setToolTip(text);
    };
    QObject::connect(&window, &TrayWindow::statusChanged, icon, [icon, &window, updateToolTip] {
        icon->setIcon(trayIcon(window.effectActive()));
        updateToolTip();
    });
    QObject::connect(&controller, &VibranceController::vibranceFromEffect, icon,
                     [updateToolTip, &trayPercent](double value) {
        trayPercent = static_cast<int>(qRound(value * 100.0));
        updateToolTip();
    });

    icon->setContextMenu(menu);
    updateToolTip();
    icon->show();
    QObject::connect(icon, &QSystemTrayIcon::activated, &window, [&window](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger) {
            window.setVisible(!window.isVisible());
        }
    });

    // Match vibrance-gui's core loop: make sure the effect is in KWin's chain.
    controller.ensureEffectLoaded();

    // Second full state sync once the event loop starts: by then the effect
    // is loaded and the startup shortcut applied, and every receiver —
    // including the tray menu actions and the tooltip — is connected.
    QTimer::singleShot(400, &controller, &VibranceController::refreshState);

    // Show the window on launch unless the user asked to open straight to
    // the tray ("Behaviour → Open directly to the tray on startup").
    // After a language change, return to where the user was.
    if (app.arguments().contains(QLatin1String(kSettingsArgument))) {
        window.showSettings();
    } else if (!storedStartHidden()) {
        window.show();
    }

    const int result = app.exec();
    if (result != kRestartExitCode) {
        return result;
    }
    // Texts are translated when widgets are built, so a new language needs a
    // new process. Free the single-instance name first, and do not hand down
    // our LANGUAGE: "same as system" must see the original one.
    dbusService.unregister();
    if (hadLanguageEnv) {
        qputenv("LANGUAGE", languageEnv);
    } else {
        qunsetenv("LANGUAGE");
    }
    return QProcess::startDetached(QCoreApplication::applicationFilePath(),
                                   {QString::fromLatin1(kSettingsArgument)}) ? 0 : 1;
}

#include "main.moc"
