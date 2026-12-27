/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later
*/

// Versioned guarantees for tray logic that lives in tray/main.cpp:
//  - the profile dialog never commits an invalid pattern (Apply on an emptied
//    pattern used to delete the profile being edited);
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

    if (s_failures == 0) {
        std::printf("tray logic guarantees: OK\n");
    }
    return s_failures == 0 ? 0 : 1;
}
