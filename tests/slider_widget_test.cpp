/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later

    Versioned guarantees for the painted sliders (tray/sliders_p.h):

      1. the vibrance groove starts grey, then runs through the spectrum in
         its natural order (red, yellow, green, blue, violet) and only ever
         gains saturation;
      2. a press maps to the value under the pointer, a drag follows it, a
         press on a mark sets that exact value, and right-to-left mirrors;
      3. the keyboard still works and pages in preset steps;
      4. the percentage box and the slider follow each other, one
         valueChanged per change;
      5. focus and the disabled state are visible without resizing.

    Runs offscreen, no session bus needed. Exit code != 0 on failure.
*/

#include "sliders_p.h"

#include <QApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QVBoxLayout>

#include <cstdio>

static int s_total = 0;
static int s_failed = 0;

static void check(bool ok, const char *what)
{
    ++s_total;
    if (!ok) {
        fprintf(stderr, "SLIDER-WIDGET-FAIL %s\n", what);
        ++s_failed;
    }
}

static void mouse(QWidget *widget, QEvent::Type type, const QPointF &pos)
{
    const bool release = type == QEvent::MouseButtonRelease;
    QMouseEvent event(type, pos, widget->mapToGlobal(pos),
                      type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      release ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}

static void click(QWidget *widget, const QPointF &pos)
{
    mouse(widget, QEvent::MouseButtonPress, pos);
    mouse(widget, QEvent::MouseButtonRelease, pos);
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    app.setStyleSheet(wvstyle::buildAppStyle(app.palette()));

    // ---- 1. spectrum order ----
    {
        check(wvslider::spectrumColor(0.0).hslSaturationF() < 0.01f, "0% is grey");
        bool hueForward = true;
        bool saturationRises = true;
        for (int i = 2; i <= 100; ++i) {
            const QColor before = wvslider::spectrumColor((i - 1) / 100.0);
            const QColor now = wvslider::spectrumColor(i / 100.0);
            hueForward = hueForward && now.hslHueF() >= before.hslHueF() - 0.005f;
            saturationRises = saturationRises
                && now.hslSaturationF() >= before.hslSaturationF() - 0.01f;
        }
        check(hueForward, "hue only moves forward through the spectrum");
        check(saturationRises, "saturation only rises");
        const auto hue = [](qreal t) { return wvslider::spectrumColor(t).hslHue(); };
        check(hue(0.10) <= 5, "red comes first");
        check(hue(0.40) > 60 && hue(0.40) < 150, "green before the middle");
        check(hue(0.75) > 180 && hue(0.75) < 250, "blue after green");
        check(hue(1.0) > 265 && hue(1.0) < 300, "violet closes the range");
    }

    // ---- 2. pointer mapping ----
    {
        wvslider::VibranceSlider slider;
        slider.resize(400, slider.sizeHint().height());
        check(slider.value() == 100, "starts neutral");
        for (int value : {0, 37, 100, 163, 200}) {
            check(slider.valueAt(slider.positionOf(value)) == value, "position maps back to its value");
        }
        click(&slider, QPointF(slider.positionOf(163), 14));
        check(slider.value() == 163, "press jumps to the pointer");

        mouse(&slider, QEvent::MouseButtonPress, QPointF(slider.positionOf(40), 14));
        check(slider.isSliderDown(), "press starts a drag");
        mouse(&slider, QEvent::MouseMove, QPointF(slider.positionOf(80), 14));
        check(slider.value() == 80, "drag follows the pointer");
        mouse(&slider, QEvent::MouseMove, QPointF(9999, 14));
        check(slider.value() == 200, "drag clamps at the end");
        mouse(&slider, QEvent::MouseButtonRelease, QPointF(9999, 14));
        check(!slider.isSliderDown(), "release ends the drag");

        for (int mark : wvslider::kMarks) {
            const qreal inward = mark == 0 ? 5.0 : -5.0;
            click(&slider, QPointF(slider.positionOf(mark) + inward, slider.height() - 4));
            check(slider.value() == mark, "a mark sets its exact value");
        }

        slider.setLayoutDirection(Qt::RightToLeft);
        check(slider.positionOf(0) > slider.positionOf(200), "right-to-left mirrors the range");
        click(&slider, QPointF(slider.positionOf(150), 14));
        check(slider.value() == 150, "mirrored press maps correctly");
    }

    // ---- 3. keyboard ----
    {
        wvslider::VibranceSlider slider;
        QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QApplication::sendEvent(&slider, &right);
        check(slider.value() == 101, "arrow keys step by one");
        slider.setValue(100);
        QKeyEvent page(QEvent::KeyPress, Qt::Key_PageUp, Qt::NoModifier);
        QApplication::sendEvent(&slider, &page);
        check(slider.value() == 125, "page keys step through the presets");
    }

    // ---- 4. percentage box ----
    {
        QWidget parent;
        wvslider::ChannelSlider slider(1, &parent);
        slider.setAccessibleName(QStringLiteral("Green"));
        QSpinBox *box = wvslider::createPercentBox(&parent, &slider);
        int changes = 0;
        QObject::connect(&slider, &QSlider::valueChanged, [&changes] { ++changes; });
        check(box->value() == 100 && box->maximum() == 200, "box mirrors value and range");
        check(box->accessibleName() == QStringLiteral("Green"), "box is named like its slider");
        slider.setValue(137);
        check(box->value() == 137 && changes == 1, "box follows the slider");
        box->setValue(80);
        check(slider.value() == 80 && changes == 2, "slider follows the box");
        check(!box->keyboardTracking(), "half-typed numbers are not applied");
    }

    // ---- 5. focus and disabled feedback ----
    {
        QWidget parent;
        auto *layout = new QVBoxLayout(&parent);
        auto *vibrance = new wvslider::VibranceSlider(&parent);
        auto *channel = new wvslider::ChannelSlider(0, &parent);
        layout->addWidget(vibrance);
        layout->addWidget(channel);
        parent.show();
        parent.activateWindow();
        app.processEvents();
        for (QSlider *slider : {static_cast<QSlider *>(vibrance), static_cast<QSlider *>(channel)}) {
            slider->clearFocus();
            app.processEvents();
            const QImage plain = slider->grab().toImage();
            slider->setFocus(Qt::TabFocusReason);
            app.processEvents();
            const QImage focused = slider->grab().toImage();
            check(focused.size() == plain.size() && focused != plain,
                  slider == vibrance ? "vibrance focus is visible, same size"
                                     : "channel focus is visible, same size");
            slider->clearFocus();
            slider->setEnabled(false);
            app.processEvents();
            check(slider->grab().toImage() != plain, "disabled looks different");
        }
    }

    fprintf(stderr, "slider_widget_test: total=%d failures=%d\n", s_total, s_failed);
    return s_failed ? 1 : 0;
}
