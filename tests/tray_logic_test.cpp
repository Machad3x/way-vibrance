/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later
*/

// Versioned guarantees for tray logic that lives in tray/main.cpp:
//  - the profile dialog never commits an invalid pattern (Apply on an emptied
//    pattern used to delete the profile being edited);
//  - the profile editor only offers to remove a rule that exists;
//  - the main window mirrors the effect: values, profiles and which pages
//    make sense for the running build;
//  - a stale echo from the effect never overrides a queued local change.

#define main wayvibrance_tray_main
#include "main.cpp"
#undef main

#include <cstdio>

static int s_failures = 0;

static void check(bool cond, const char *what)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL %s\n", what);
        ++s_failures;
    }
}

int main(int argc, char **argv)
{
    // Never talk to (or change) a live effect in the developer's session.
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent");
    QApplication app(argc, argv);

    ProfileDialog dialog(true);
    auto *buttons = dialog.findChild<QDialogButtonBox *>();
    auto *ok = buttons->button(QDialogButtonBox::Ok);
    auto *apply = buttons->button(QDialogButtonBox::Apply);
    auto *pattern = dialog.findChildren<QLineEdit *>().first();

    check(!ok->isEnabled() && !apply->isEnabled(), "blank dialog cannot be committed");
    dialog.setFields(false, QStringLiteral("firefox"), 125);
    check(ok->isEnabled() && !apply->isEnabled(), "untouched rule: OK only");
    pattern->setText(QStringLiteral("firefox*"));
    check(ok->isEnabled() && apply->isEnabled(), "valid edit can be applied");
    for (const char *bad : {"", "   ", "a|b"}) {
        pattern->setText(QString::fromLatin1(bad));
        check(!ok->isEnabled() && !apply->isEnabled(), "invalid pattern cannot be committed");
    }

    QPushButton *remove = nullptr;
    for (QPushButton *button : dialog.findChildren<QPushButton *>()) {
        if (button->text() == ProfileDialog::tr("Remove profile")) {
            remove = button;
        }
    }
    check(remove->isHidden(), "a new profile cannot be removed");
    dialog.setAppliedOnce(true);
    check(!remove->isHidden(), "an existing profile can be removed");
    int removals = 0;
    QObject::connect(&dialog, &ProfileDialog::removeRequested, [&removals] { ++removals; });
    remove->click();
    check(removals == 1, "remove is requested once");

    VibranceController controller;
    int vibranceEchoes = 0;
    int gainEchoes = 0;
    QObject::connect(&controller, &VibranceController::vibranceFromEffect, [&] { ++vibranceEchoes; });
    QObject::connect(&controller, &VibranceController::rgbGainsFromEffect, [&] { ++gainEchoes; });
    const auto echo = [&controller] {
        QMetaObject::invokeMethod(&controller, "onVibranceChanged", Q_ARG(double, 0.5));
        QMetaObject::invokeMethod(&controller, "onRGBGainsChanged", Q_ARG(double, 0.5),
                                  Q_ARG(double, 0.5), Q_ARG(double, 0.5));
    };
    echo();
    check(vibranceEchoes == 1 && gainEchoes == 1, "echoes reach the UI when idle");
    controller.requestVibrancePercent(150);
    controller.requestRGBGains(1.2, 1.0, 1.0);
    echo();
    check(vibranceEchoes == 1 && gainEchoes == 1, "queued local change wins over an echo");

    VibranceController idle;
    TrayWindow window(&idle);
    auto *nav = window.findChild<QListWidget *>(QStringLiteral("wvNav"));
    auto *pages = window.findChild<QStackedWidget *>();
    auto *profiles = window.findChild<QListWidget *>(QStringLiteral("wvProfiles"));
    check(nav->count() == 3 && nav->count() == pages->count(), "one page per sidebar entry");
    check(nav->currentRow() == 0 && pages->currentIndex() == 0, "opens on Global Color");
    check(nav->item(1)->isHidden(), "no profiles page without support for it");
    Q_EMIT idle.profilesSupportChanged(true);
    check(!nav->item(1)->isHidden(), "profiles page appears with support");
    nav->setCurrentRow(1);
    check(pages->currentIndex() == 1, "the sidebar switches pages");

    Q_EMIT idle.appRulesFromEffect({QStringLiteral("app:firefox|0.9"), QStringLiteral("broken"),
                                    QStringLiteral("title:*Ring*|1.5|1.1,1,1|Ring")});
    check(profiles->count() == 2, "unparseable entries are skipped");
    check(profiles->item(1)->data(ProfileDelegate::NameRole).toString() == QLatin1String("Ring")
              && profiles->item(1)->data(ProfileDelegate::PercentRole).toInt() == 150,
          "a row shows the profile's own values");
    check(nav->item(1)->data(NavDelegate::CountRole).toInt() == 2, "the sidebar counts profiles");
    Q_EMIT idle.profilesSupportChanged(false);
    check(pages->currentIndex() == 0, "losing profile support leaves its page");

    Q_EMIT idle.vibranceFromEffect(1.37);
    check(window.findChildren<QSlider *>().first()->value() == 137, "the slider follows the effect");

    // Footer and switch label: loaded and switched on are different things.
    auto *enabled = window.findChild<QCheckBox *>(QStringLiteral("wvEnabled"));
    auto *status = window.findChild<QLabel *>(QStringLiteral("wvStatus"));
    check(status->text() == TrayWindow::tr("Effect not loaded"), "footer: not loaded");
    Q_EMIT idle.availableChanged(true);
    check(status->text() == TrayWindow::tr("Effect active"), "footer: active");
    Q_EMIT idle.enabledFromEffect(false);
    check(status->text() == TrayWindow::tr("Effect off"), "footer: switched off");
    check(enabled->text() == TrayWindow::tr("Disabled"), "switch label: off");
    enabled->click();
    check(status->text() == TrayWindow::tr("Effect active"), "footer follows a click");
    check(enabled->text() == TrayWindow::tr("Enabled"), "switch label: on");
    enabled->click();
    Q_EMIT idle.availableChanged(false);
    check(status->text() == TrayWindow::tr("Effect not loaded"), "not loaded wins over off");

    if (s_failures == 0) {
        std::printf("tray logic guarantees: OK\n");
    }
    return s_failures == 0 ? 0 : 1;
}
