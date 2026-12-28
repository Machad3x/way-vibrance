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

#include <QTemporaryDir>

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
    // Trash can: asks for that row, without opening the editor or selecting.
    Q_EMIT idle.availableChanged(true);
    window.show();
    app.processEvents();
    const auto clickAt = [&](const QPoint &pos) {
        QWidget *view = profiles->viewport();
        for (QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent event(type, pos, view->mapToGlobal(pos), Qt::LeftButton,
                              type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                              Qt::NoModifier);
            QApplication::sendEvent(view, &event);
        }
    };
    const auto questions = [&window] {
        QList<QMessageBox *> open;
        for (QMessageBox *box : window.findChildren<QMessageBox *>()) {
            if (box->isVisible()) {
                open.append(box);
            }
        }
        return open;
    };
    for (Qt::LayoutDirection direction : {Qt::LeftToRight, Qt::RightToLeft}) {
        window.setLayoutDirection(direction);
        app.processEvents();
        profiles->setCurrentRow(0);
        clickAt(ProfileDelegate::trashRect(direction, profiles->visualItemRect(profiles->item(1))).center());
        const QList<QMessageBox *> open = questions();
        check(open.size() == 1 && open.first()->text().contains(QLatin1String("Ring")),
              "trash can asks about its own row");
        check(profiles->currentRow() == 0, "trash can does not select the row");
        for (QMessageBox *box : open) {
            box->reject();
        }
    }
    window.setLayoutDirection(Qt::LeftToRight);
    check(questions().isEmpty(), "cancel closes the question");

    // Pausing: only offered when the effect can do it, shown on the row.
    const auto pausedAt = [&](int row) {
        return profiles->item(row)->data(ProfileDelegate::PausedRole).toBool();
    };
    const auto switchCenter = [&](int row) {
        return ProfileDelegate::switchRect(Qt::LeftToRight, profiles->visualItemRect(profiles->item(row)))
            .center();
    };
    auto *delegate = static_cast<ProfileDelegate *>(profiles->itemDelegate());
    Q_EMIT idle.pausedRulesFromEffect(false, {});
    check(!delegate->showSwitch, "an older effect gets no switches");
    Q_EMIT idle.pausedRulesFromEffect(true, {QStringLiteral("title:*ring*")});
    check(delegate->showSwitch && !pausedAt(0) && pausedAt(1), "the paused profile is marked");
    check(profiles->item(1)->text() != profiles->item(1)->data(ProfileDelegate::SpokenRole).toString(),
          "a screen reader hears that it is paused");
    Q_EMIT idle.appRulesFromEffect({QStringLiteral("title:*Ring*|1.2"), QStringLiteral("app:firefox|0.9")});
    check(pausedAt(0) && !pausedAt(1), "the mark follows its profile, not its row");
    app.processEvents();
    profiles->setCurrentRow(0);
    clickAt(switchCenter(1));
    check(profiles->currentRow() == 0 && questions().isEmpty()
              && !QApplication::activeModalWidget(),
          "the switch neither selects, edits nor removes the profile");
    Q_EMIT idle.pausedRulesFromEffect(true, {});
    check(!pausedAt(0) && !pausedAt(1), "resuming clears the mark");
    check(profiles->count() == 2, "cancel keeps the profile");
    window.hide();
    Q_EMIT idle.availableChanged(false);

    Q_EMIT idle.profilesSupportChanged(false);
    check(pages->currentIndex() == 0, "losing profile support leaves its page");

    Q_EMIT idle.vibranceFromEffect(1.37);
    check(window.findChildren<QSlider *>().first()->value() == 137, "the slider follows the effect");

    // Footer and switch label: loaded and switched on are different things.
    auto *enabled = window.findChild<QCheckBox *>(QStringLiteral("wvEnabled"));
    auto *status = window.findChild<QLabel *>(QStringLiteral("wvStatus"));
    const auto *globalSlider = static_cast<wvslider::PaintedSlider *>(window.findChildren<QSlider *>().first());
    int statusSignals = 0;
    QObject::connect(&window, &TrayWindow::statusChanged, [&statusSignals] { ++statusSignals; });
    check(status->text() == TrayWindow::tr("Effect not loaded"), "footer: not loaded");
    check(!window.effectActive(), "not active while not loaded");
    Q_EMIT idle.availableChanged(true);
    check(status->text() == TrayWindow::tr("Effect active"), "footer: active");
    check(window.effectActive() && !globalSlider->isFaded(), "active: full colours");
    Q_EMIT idle.enabledFromEffect(false);
    check(status->text() == TrayWindow::tr("Effect off"), "footer: switched off");
    check(enabled->text() == TrayWindow::tr("Disabled"), "switch label: off");
    check(!window.effectActive() && statusSignals == 2, "the tray icon hears about it");
    check(globalSlider->isFaded() && globalSlider->isEnabled(), "off: faded but adjustable");
    enabled->click();
    check(status->text() == TrayWindow::tr("Effect active"), "footer follows a click");
    check(!globalSlider->isFaded(), "colours come back when switched on");
    check(enabled->text() == TrayWindow::tr("Enabled"), "switch label: on");
    enabled->click();
    Q_EMIT idle.availableChanged(false);
    check(status->text() == TrayWindow::tr("Effect not loaded"), "not loaded wins over off");

    // Maximized: the content stops growing and stays centred.
    window.resize(1920, 1000);
    window.show();
    app.processEvents();
    const auto *content = window.findChild<QWidget *>(QStringLiteral("wvContent"));
    const int left = content->x() - nav->window()->findChild<QWidget *>(QStringLiteral("wvSidebar"))->width();
    const int right = window.centralWidget()->width() - content->geometry().right() - 1;
    check(content->width() == content->maximumWidth(), "content width is capped");
    check(qAbs(left - right) <= 1, "content is centred");
    window.resize(window.minimumSizeHint());
    app.processEvents();
    check(content->geometry().right() + 1 == window.centralWidget()->width(),
          "a small window gives the content everything");
    window.hide();

    // The logo is embedded, and old autostart entries switch to it without
    // losing anything else.
    check(!appIcon().pixmap(22, 22).isNull(), "the app icon renders");
    QTemporaryDir dir;
    const QString entryPath = dir.filePath(QStringLiteral("entry.desktop"));
    QFile entry(entryPath);
    check(entry.open(QIODevice::WriteOnly), "autostart entry written");
    entry.write("[Desktop Entry]\nIcon=preferences-desktop-color\nHidden=true\n");
    entry.close();
    updateAutostartIcon(entryPath);
    check(entry.open(QIODevice::ReadOnly)
              && entry.readAll() == "[Desktop Entry]\nIcon=wayvibrance\nHidden=true\n",
          "only the icon of an old autostart entry changes");

    // Tray icon: greyed out while the effect is off.
    QPixmap red(22, 22);
    red.fill(Qt::red);
    const QColor off = fadedIcon(QIcon(red)).pixmap(22, 22).toImage().pixelColor(11, 11);
    check(off.red() == off.green() && off.green() == off.blue() && off.alpha() < 255,
          "the inactive icon is grey and faded");

    if (s_failures == 0) {
        std::printf("tray logic guarantees: OK\n");
    }
    return s_failures == 0 ? 0 : 1;
}
