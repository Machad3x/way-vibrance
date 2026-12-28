/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later
*/

// Versioned guarantee for per-app profile (de)serialization: a rule survives
// a serializedRule() -> parseRule() round trip with its kind, pattern,
// vibrance, channel gains and display name intact.
//
// Versioned guarantee for kwinrc persistence: writing the effect's group
// through the shared config must leave every OTHER group in kwinrc alone —
// an earlier implementation renamed a one-group temp file over kwinrc and
// wiped the rest of the user's KWin settings on the first persist.

#include "vibranceeffect.h"

#include <KConfig>
#include <KConfigGroup>
#include <KSharedConfig>

#include <QCoreApplication>
#include <QDir>
#include <QMap>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>

#include <cstdio>

static int s_failures = 0;

static void check(bool cond, const char *what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL %s\n", what);
        ++s_failures;
    }
}

static bool roundtrip(const KWin::VibranceEffect::AppRule &in)
{
    const QString ser = KWin::VibranceEffect::serializedRule(in);
    KWin::VibranceEffect::AppRule out{};
    if (!KWin::VibranceEffect::parseRule(ser, out)) {
        std::fprintf(stderr, "parseRule failed for: %s\n", qPrintable(ser));
        return false;
    }
    if (out.titleMatch != in.titleMatch) return false;
    if (out.pattern != in.pattern) return false;
    if (!qFuzzyCompare(out.vibrance, in.vibrance)) return false;
    if (!qFuzzyCompare(out.gains.x(), in.gains.x())) return false;
    if (!qFuzzyCompare(out.gains.y(), in.gains.y())) return false;
    if (!qFuzzyCompare(out.gains.z(), in.gains.z())) return false;
    if (out.displayName != in.displayName) return false;
    // Re-serialize and compare to lock the canonical form.
    if (KWin::VibranceEffect::serializedRule(out) != ser) return false;
    return true;
}

static QString ruleKey(const QString &serialized)
{
    const int firstSep = serialized.indexOf(QLatin1Char('|'));
    return QString::fromLatin1(QUrl::toPercentEncoding(serialized.left(firstSep)));
}

static QString ruleValue(const QString &serialized)
{
    return serialized.mid(serialized.indexOf(QLatin1Char('|')) + 1);
}

// File-level persistence guarantee: writeConfigGroup() through the shared
// kwinrc config must (a) keep foreign groups intact, (b) replace stale
// effect entries and stale rule keys, (c) persist rules and their order,
// and (d) drop the rules group entirely when no rules remain.
static void persistenceGuarantees()
{
    const QString configPath =
        QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
            .filePath(QStringLiteral("kwinrc"));

    // Seed kwinrc the way a real session looks: foreign KWin settings plus
    // an earlier wayvibrance state (a stale value and a stale rule).
    auto config = KSharedConfig::openConfig(QStringLiteral("kwinrc"));
    {
        KConfigGroup win(config, QStringLiteral("Windows"));
        win.writeEntry("DelayFocus", 200);
        KConfigGroup wv(config, QStringLiteral("Effect-wayvibrance"));
        wv.writeEntry("Vibrance", 9.9); // stale value, must be replaced
        KConfigGroup staleRules = wv.group(QStringLiteral("WayVibranceAppRules"));
        staleRules.writeEntry(QStringLiteral("app%3Aold"), QStringLiteral("1.0"));
        check(config->sync(), "seed sync");
    }

    KWin::VibranceEffect::AppRule r1;
    r1.pattern = QStringLiteral("com.example.app");
    r1.vibrance = 1.4;
    r1.displayName = QStringLiteral("Example");
    KWin::VibranceEffect::AppRule r2;
    r2.titleMatch = true;
    r2.pattern = QStringLiteral("*game*");
    r2.vibrance = 0.8;
    r2.gains = QVector3D(1.2f, 0.9f, 1.1f);
    r2.paused = true;
    const QVector<KWin::VibranceEffect::AppRule> rules{r1, r2};
    const QString ser1 = KWin::VibranceEffect::serializedRule(r1);
    const QString ser2 = KWin::VibranceEffect::serializedRule(r2);

    {
        KConfigGroup wv(config, QStringLiteral("Effect-wayvibrance"));
        KWin::VibranceEffect::writeConfigGroup(wv, 1.5, true, false,
                                               QStringLiteral("DP-1"),
                                               QVector3D(1.1f, 1.0f, 0.9f), rules);
        check(config->sync(), "persist sync");
    }

    // Read the file back through a fresh standalone config — exactly what a
    // KWin restart sees on disk.
    {
        KConfig verify(configPath, KConfig::SimpleConfig);
        KConfigGroup win(&verify, QStringLiteral("Windows"));
        check(win.readEntry("DelayFocus", 0) == 200,
              "foreign group survives persist");

        KConfigGroup wv(&verify, QStringLiteral("Effect-wayvibrance"));
        check(qFuzzyCompare(wv.readEntry("Vibrance", 0.0), 1.5), "vibrance replaced");
        check(wv.readEntry("PrimaryOutput", QString()) == QStringLiteral("DP-1"),
              "primary output written");
        // Gains are stored at float precision (the effect keeps a QVector3D);
        // compare against the same float value, not the decimal literal.
        check(qFuzzyCompare(wv.readEntry("RedGain", 0.0), static_cast<qreal>(1.1f)),
              "red gain written");
        check(qFuzzyCompare(wv.readEntry("GreenGain", 0.0), 1.0), "green gain written");
        check(qFuzzyCompare(wv.readEntry("BlueGain", 0.0), static_cast<qreal>(0.9f)),
              "blue gain written");

        // Same access pattern the effect itself uses when loading.
        KConfigGroup rulesCfg = wv.group(QStringLiteral("WayVibranceAppRules"));
        const QMap<QString, QString> entries = rulesCfg.entryMap();
        check(entries.size() == 2, "exactly two rule keys (stale one removed)");
        check(!entries.contains(QStringLiteral("app%3Aold")), "stale rule key removed");
        check(entries.value(ruleKey(ser1)) == ruleValue(ser1), "rule 1 persisted");
        check(entries.value(ruleKey(ser2)) == ruleValue(ser2), "rule 2 persisted");
        const QStringList order = wv.readEntry(QStringLiteral("WayVibranceAppRuleOrder"),
                                                QStringList());
        check(order == QStringList{ruleKey(ser1), ruleKey(ser2)}, "rule order persisted");
        const QStringList paused = wv.readEntry(QStringLiteral("WayVibranceAppRulesPaused"),
                                                QStringList());
        check(paused == QStringList{ruleKey(ser2)}, "paused rule persisted");
        // Builds without pausing accept two to four fields: the entry itself
        // must not change, or they would drop the profile.
        check(ruleValue(ser2) == QStringLiteral("0.8|1.2,0.9,1.1"), "pausing leaves the entry alone");
    }

    // Emptying the rules must drop the group and the order key, and still
    // not touch foreign groups.
    {
        KConfigGroup wv(config, QStringLiteral("Effect-wayvibrance"));
        KWin::VibranceEffect::writeConfigGroup(wv, 1.5, true, false, QString(),
                                               QVector3D(1.0f, 1.0f, 1.0f), {});
        check(config->sync(), "clear sync");

        KConfig verify(configPath, KConfig::SimpleConfig);
        KConfigGroup win(&verify, QStringLiteral("Windows"));
        check(win.readEntry("DelayFocus", 0) == 200,
              "foreign group survives rules clear");
        KConfigGroup wvFresh(&verify, QStringLiteral("Effect-wayvibrance"));
        check(!wvFresh.hasGroup(QStringLiteral("WayVibranceAppRules")),
              "rules group dropped when empty");
        check(!wvFresh.hasKey(QStringLiteral("WayVibranceAppRuleOrder")),
              "order key dropped when empty");
        check(!wvFresh.hasKey(QStringLiteral("WayVibranceAppRulesPaused")),
              "paused key dropped when empty");
    }
}

// A change still inside the save debounce must survive a config reload, and
// the effect must keep fullscreen windows off direct scanout.
static void liveEffectGuarantees()
{
    KWin::VibranceEffect effect;
    check(effect.blocksDirectScanout(), "direct scanout blocked while active");
    effect.setVibrance(1.7);
    effect.reconfigure(KWin::Effect::ReconfigureAll);
    check(qFuzzyCompare(effect.vibrance(), 1.7), "unsaved change survives a reload");

    // External edits are still honoured when nothing is pending.
    KConfig external(QStringLiteral("kwinrc"));
    external.group(QStringLiteral("Effect-wayvibrance")).writeEntry("Vibrance", 0.6);
    check(external.sync(), "external edit sync");
    effect.reconfigure(KWin::Effect::ReconfigureAll);
    check(qFuzzyCompare(effect.vibrance(), 0.6), "external edit picked up");
}

// Pausing keeps a profile with its values, survives edits and a restart, and
// configs from before the feature load with every profile active.
static void pauseGuarantees()
{
    using KWin::VibranceEffect;
    {
        KConfig old(QStringLiteral("kwinrc"));
        KConfigGroup group = old.group(QStringLiteral("Effect-wayvibrance"));
        group.writeEntry("Vibrance", 1.0);
        group.deleteEntry("WayVibranceAppRulesPaused");
        KConfigGroup rules = group.group(QStringLiteral("WayVibranceAppRules"));
        rules.writeEntry(QStringLiteral("app%3Afirefox"), QStringLiteral("1.5"));
        rules.writeEntry(QStringLiteral("title%3A%2Agame%2A"), QStringLiteral("0.8|1.2,0.9,1.1|Game"));
        check(old.sync(), "old config sync");
    }
    VibranceEffect effect;
    effect.reconfigure(KWin::Effect::ReconfigureAll);
    const QStringList before = effect.appRules();
    check(before.size() == 2 && effect.pausedAppRules().isEmpty(), "old profiles load as active");
    check(effect.isActive(), "active profiles keep the effect running");

    int signalCount = 0;
    QStringList last;
    QObject::connect(&effect, &VibranceEffect::pausedAppRulesChanged, &effect,
                     [&](const QStringList &paused) { ++signalCount; last = paused; });
    effect.setAppRulePaused(QStringLiteral("app:FIREFOX"), true);
    check(signalCount == 1 && last == QStringList{QStringLiteral("app:firefox")}, "pause is announced");
    effect.setAppRulePaused(QStringLiteral("app:firefox"), true);
    effect.setAppRulePaused(QStringLiteral("app:unknown"), true);
    check(signalCount == 1, "no signal without a change");
    check(effect.appRules() == before, "pausing changes no value");
    check(effect.isActive(), "one active profile is enough");
    effect.setAppRulePaused(QStringLiteral("title:*game*"), true);
    check(!effect.isActive(), "only paused profiles: nothing to do");

    effect.setAppRuleFull(QStringLiteral("app:firefox"), 1.7, 1.0, 1.0, 1.0);
    check(effect.pausedAppRules().size() == 2, "editing keeps a profile paused");
    effect.reconfigure(KWin::Effect::ReconfigureAll); // writes, then reads back
    check(effect.appRules().size() == 2 && effect.pausedAppRules().size() == 2,
          "paused profiles survive a restart");
    effect.setAppRulePaused(QStringLiteral("app:firefox"), false);
    check(effect.isActive(), "resuming brings the effect back");
    effect.removeAppRule(QStringLiteral("title:*game*"));
    effect.setAppRule(QStringLiteral("title:*game*"), 1.2);
    check(effect.pausedAppRules().isEmpty(), "a removed profile does not come back paused");
}

int main(int argc, char **argv)
{
    // Redirect all config access to a throwaway directory BEFORE anything
    // touches QStandardPaths or KConfig.
    QTemporaryDir cfgDir;
    if (!cfgDir.isValid()) {
        std::fprintf(stderr, "FAIL cannot create temp config dir\n");
        return 1;
    }
    qputenv("XDG_CONFIG_HOME", cfgDir.path().toUtf8());
    // The effect registers org.wayvibrance: keep it off the real session bus.
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");

    QCoreApplication app(argc, argv);

    {
        KWin::VibranceEffect::AppRule r;
        r.titleMatch = false;
        r.pattern = QStringLiteral("com.example.app");
        r.vibrance = 1.4;
        r.gains = QVector3D(1.0f, 1.0f, 1.0f);
        r.displayName = QStringLiteral("Example");
        check(roundtrip(r), "app rule with name");
    }
    {
        KWin::VibranceEffect::AppRule r;
        r.titleMatch = true;
        r.pattern = QStringLiteral("*game*");
        r.vibrance = 0.8;
        r.gains = QVector3D(1.2f, 0.9f, 1.1f);
        check(roundtrip(r), "title rule with gains");
    }
    {
        KWin::VibranceEffect::AppRule r;
        r.pattern = QStringLiteral("firefox");
        r.vibrance = 1.0;
        r.gains = QVector3D(1.0f, 1.0f, 1.0f);
        check(roundtrip(r), "neutral gains, no name");
    }
    {
        // Gains + name both present: name lands in 4th slot.
        KWin::VibranceEffect::AppRule r;
        r.pattern = QStringLiteral("steam");
        r.vibrance = 2.0;
        r.gains = QVector3D(0.5f, 0.5f, 0.5f);
        r.displayName = QStringLiteral("Steam");
        check(roundtrip(r), "gains and name");
    }

    // Invalid inputs must be rejected.
    {
        KWin::VibranceEffect::AppRule out{};
        check(!KWin::VibranceEffect::parseRule(QStringLiteral(""), out),
              "empty rejected");
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("app:foo"), out),
              "missing vibrance rejected");
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("app:foo|abc"), out),
              "non-numeric vibrance rejected");
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("app:foo|1.0|1,2"), out),
              "partial gains rejected");
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("app:foo|1.0|1,2,3,4"), out),
              "too many gain fields rejected");
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("app: |1.0"), out),
              "empty pattern rejected");
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("app:foo|1.0|1,2,3|a|b"), out),
              "too many fields rejected");
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("title:|1.0"), out),
              "empty title pattern rejected");
        // Pipe inside the pattern would create an extra field -> rejected.
        check(!KWin::VibranceEffect::parseRule(QStringLiteral("app:a|b|1.0"), out),
              "pipe in pattern rejected");
        // Oversized serialized input: parseRule itself does not enforce the
        // prefixed-pattern cap, but a huge field count is rejected.
        QString huge = QStringLiteral("app:x|1.0");
        for (int i = 0; i < 10; ++i) huge += QStringLiteral("|1,1,1");
        check(!KWin::VibranceEffect::parseRule(huge, out),
              "excessive fields rejected");
    }
    // Round trip preserves unicode display names.
    {
        KWin::VibranceEffect::AppRule r;
        r.pattern = QStringLiteral("app");
        r.vibrance = 1.0;
        r.displayName = QStringLiteral("Café — naïve");
        check(roundtrip(r), "unicode display name");
    }

    persistenceGuarantees();
    liveEffectGuarantees();
    pauseGuarantees();

    if (s_failures == 0) {
        std::printf("config round-trip and persistence guarantees: OK\n");
    }
    return s_failures == 0 ? 0 : 1;
}
