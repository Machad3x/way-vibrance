/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later

    Painted sliders shared by the main window and the per-app dialog.

      * VibranceSlider: the groove itself shows what the value does. It runs
        through the visible spectrum in its natural order (red, orange,
        yellow, green, cyan, blue, violet) while the saturation rises from
        plain grey at 0%. The part past the handle is dimmed. Clickable
        percentage marks sit below it.
      * ChannelSlider: an R/G/B gain. 100% is neutral and sits in the middle,
        so the groove fills from the middle towards the handle and an
        untouched channel shows no fill at all.

    Both stay plain QSliders for everything but painting and mouse mapping:
    keyboard handling, accessibility and valueChanged are inherited. Every
    theme colour comes from the live QPalette (see style_p.h).
*/

#pragma once

#include "style_p.h"

#include <QColor>
#include <QEvent>
#include <QFontMetrics>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QSlider>
#include <QSpinBox>
#include <QString>
#include <QWidget>

#include <cmath>
#include <iterator>

namespace wvslider {

/// Quick values offered by the tray menu; the sliders page in the same steps.
inline constexpr int kPresetValues[] = {0, 25, 50, 75, 100, 125, 150, 175, 200};
inline constexpr int kPresetStep = 25;

/// Percentages labelled under the vibrance slider.
inline constexpr int kMarks[] = {0, 50, 100, 150, 200};

/// The neutral value: no change to the picture.
inline constexpr int kNeutral = 100;

/**
 * Groove colour of the vibrance slider at @p t (0 = start, 1 = end).
 *
 * The hue only ever moves forward through the spectrum, from red to violet,
 * and the saturation only ever rises. It rises quickly at first so that the
 * red end is still recognisable next to the grey start.
 */
inline QColor spectrumColor(qreal t)
{
    t = qBound<qreal>(0.0, t, 1.0);
    constexpr qreal kGreyEnd = 0.10; // red is held while the grey fades out
    constexpr qreal kVioletHue = 285.0 / 360.0;
    const qreal hue = kVioletHue * qMax<qreal>(0.0, (t - kGreyEnd) / (1.0 - kGreyEnd));
    const qreal saturation = 0.9 * std::pow(t, 0.3);
    return QColor::fromHslF(float(hue), float(saturation), 0.56f);
}

/// Shared geometry, mouse mapping and handle of the painted sliders.
class PaintedSlider : public QSlider
{
public:
    explicit PaintedSlider(QWidget *parent = nullptr)
        : QSlider(Qt::Horizontal, parent)
    {
        setRange(0, 200);
        setValue(kNeutral);
        setPageStep(kPresetStep);
        setCursor(Qt::PointingHandCursor);
    }

    /// Horizontal centre of the handle for @p value (mirrored in RTL).
    qreal positionOf(int value) const
    {
        const qreal span = width() - 2 * kPad;
        const qreal ratio = maximum() > minimum()
            ? qreal(value - minimum()) / (maximum() - minimum())
            : 0.0;
        return kPad + span * (isMirrored() ? 1.0 - ratio : ratio);
    }

    int valueAt(qreal x) const
    {
        const qreal span = qMax(1, width() - 2 * kPad);
        qreal ratio = qBound<qreal>(0.0, (x - kPad) / span, 1.0);
        if (isMirrored()) {
            ratio = 1.0 - ratio;
        }
        return minimum() + qRound(ratio * (maximum() - minimum()));
    }

    /// Fades the colours while the effect is switched off: the slider can still
    /// be adjusted, but nothing it shows reaches the screen.
    void setFaded(bool faded)
    {
        if (m_faded != faded) {
            m_faded = faded;
            update();
        }
    }
    bool isFaded() const { return m_faded; }

protected:
    bool isMirrored() const { return layoutDirection() == Qt::RightToLeft; }

    /// Vertical centre of the groove.
    virtual qreal grooveY() const { return height() / 2.0; }

    // QSlider asks the style where its handle is, which does not match what
    // is painted here, so the pointer is mapped directly: press anywhere to
    // jump there, then drag.
    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton) {
            event->ignore();
            return;
        }
        event->accept();
        setSliderDown(true);
        setValue(valueAt(event->position().x()));
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (!isSliderDown()) {
            event->ignore();
            return;
        }
        event->accept();
        setValue(valueAt(event->position().x()));
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || !isSliderDown()) {
            event->ignore();
            return;
        }
        event->accept();
        setSliderDown(false);
    }

    void changeEvent(QEvent *event) override
    {
        if (event->type() == QEvent::EnabledChange) {
            setCursor(isEnabled() ? Qt::PointingHandCursor : Qt::ArrowCursor);
        }
        QSlider::changeEvent(event);
    }

    /// Palette with the active group forced: cards do not dim with a control.
    wvstyle::ThemeColors colors() const
    {
        QPalette active = palette();
        active.setCurrentColorGroup(QPalette::Active);
        return wvstyle::themeColors(active);
    }

    void paintHandle(QPainter &painter, const wvstyle::ThemeColors &theme, const QColor &fill,
                     qreal radius) const
    {
        const QPointF center(positionOf(value()), grooveY());
        if (hasFocus() && isEnabled()) {
            painter.setPen(QPen(theme.text, 1.5));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(center, radius + 2.5, radius + 2.5);
        }
        painter.setPen(QPen(theme.groove, 1.0));
        painter.setBrush(isEnabled() ? shade(theme, fill) : theme.groove);
        painter.drawEllipse(center, radius, radius);
    }

    /// @p color as it is painted right now. Opaque, so that the groove does
    /// not show through the handle.
    QColor shade(const wvstyle::ThemeColors &theme, const QColor &color) const
    {
        return m_faded ? wvstyle::blend(theme.card, color, 0.45) : color;
    }

    static constexpr int kPad = 14;

private:
    bool m_faded = false;
};

class VibranceSlider : public PaintedSlider
{
public:
    explicit VibranceSlider(QWidget *parent = nullptr)
        : PaintedSlider(parent)
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override
    {
        return QSize(320, kGrooveArea + fontMetrics().height() + 2);
    }

    QSize minimumSizeHint() const override
    {
        const int label = fontMetrics().horizontalAdvance(markText(200));
        return QSize(int(std::size(kMarks)) * (label + 10), sizeHint().height());
    }

    /// Paints the groove alone; the profile list uses it as a small gauge.
    static void paintGroove(QPainter &painter, const QRectF &rect, qreal ratio,
                            const QColor &surface, bool mirrored, bool enabled = true)
    {
        const qreal radius = rect.height() / 2.0;
        QPainterPath path;
        path.addRoundedRect(rect, radius, radius);

        // The hue stops are dense enough for RGB interpolation between them
        // to be indistinguishable from the spectrum itself.
        QLinearGradient gradient(mirrored ? rect.topRight() : rect.topLeft(),
                                 mirrored ? rect.topLeft() : rect.topRight());
        constexpr int kStops = 24;
        for (int i = 0; i <= kStops; ++i) {
            QColor stop = spectrumColor(qreal(i) / kStops);
            if (!enabled) {
                stop = QColor::fromHslF(0.0f, 0.0f, stop.lightnessF());
            }
            gradient.setColorAt(qreal(i) / kStops, stop);
        }
        painter.fillPath(path, gradient);

        QRectF rest = rect;
        const qreal split = rect.width() * qBound<qreal>(0.0, ratio, 1.0);
        if (mirrored) {
            rest.setRight(rect.right() - split);
        } else {
            rest.setLeft(rect.left() + split);
        }
        QColor veil = surface;
        veil.setAlphaF(enabled ? 0.62f : 0.75f);
        painter.save();
        painter.setClipRect(rest);
        painter.fillPath(path, veil);
        painter.restore();
    }

protected:
    qreal grooveY() const override { return kGrooveArea / 2.0; }

    void mousePressEvent(QMouseEvent *event) override
    {
        // A press on a mark means that exact value, not the nearest pixel.
        if (event->button() == Qt::LeftButton && event->position().y() > kGrooveArea) {
            const qreal reach = fontMetrics().horizontalAdvance(markText(200)) / 2.0 + 6.0;
            for (int mark : kMarks) {
                if (qAbs(event->position().x() - positionOf(mark)) <= reach) {
                    event->accept();
                    setValue(mark);
                    return;
                }
            }
        }
        PaintedSlider::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const wvstyle::ThemeColors theme = colors();

        const QRectF groove(kPad, grooveY() - kGroove / 2.0, width() - 2 * kPad, kGroove);
        const qreal range = qMax(1, maximum() - minimum());
        painter.setOpacity(isFaded() ? 0.3 : 1.0);
        paintGroove(painter, groove, (value() - minimum()) / range, theme.card, isMirrored(),
                    isEnabled());
        painter.setOpacity(1.0);
        paintHandle(painter, theme, QColor(Qt::white), 9.0);

        painter.setFont(font());
        for (int mark : kMarks) {
            const QString text = markText(mark);
            const qreal textWidth = fontMetrics().horizontalAdvance(text);
            // Centred on its position, but never past the widget's edges.
            const qreal x = qBound<qreal>(0.0, positionOf(mark) - textWidth / 2.0,
                                          width() - textWidth);
            painter.setPen(isEnabled() && mark == value() ? theme.text : theme.muted);
            painter.drawText(QRectF(x, kGrooveArea, textWidth + 1, height() - kGrooveArea),
                             Qt::AlignCenter, text);
        }
    }

private:
    static QString markText(int percent) { return QStringLiteral("%1%").arg(percent); }

    static constexpr int kGrooveArea = 28;
    static constexpr int kGroove = 12;
};

class ChannelSlider : public PaintedSlider
{
public:
    /// @p channel: 0 = red, 1 = green, 2 = blue.
    explicit ChannelSlider(int channel, QWidget *parent = nullptr)
        : PaintedSlider(parent)
        , m_channel(qBound(0, channel, 2))
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override { return QSize(240, 26); }
    QSize minimumSizeHint() const override { return QSize(120, 26); }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const wvstyle::ThemeColors theme = colors();
        const QColor accent = isEnabled() ? theme.channel[m_channel] : theme.groove;
        const qreal y = grooveY();
        const qreal middle = positionOf(kNeutral);
        const qreal handle = positionOf(value());

        painter.setPen(Qt::NoPen);
        painter.setBrush(theme.groove);
        painter.drawRoundedRect(QRectF(kPad, y - 2.0, width() - 2 * kPad, 4.0), 2.0, 2.0);
        painter.drawRect(QRectF(middle - 0.75, y - 7.0, 1.5, 14.0));
        painter.setBrush(shade(theme, accent));
        painter.drawRect(QRectF(qMin(middle, handle), y - 2.0, qAbs(handle - middle), 4.0));
        paintHandle(painter, theme, accent, 7.5);
    }

private:
    int m_channel;
};

/// Spin box sized for "200%" and one text line. Styles add their own frame and
/// button margins on top of the sheet's, which made it half again as tall.
class PercentBox : public QSpinBox
{
public:
    using QSpinBox::QSpinBox;
    QSize sizeHint() const override
    {
        const QFontMetrics metrics = fontMetrics();
        return QSize(metrics.horizontalAdvance(QStringLiteral("200%")) + 32, metrics.height() + 12);
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
};

/**
 * Creates the editable percentage next to @p slider and keeps both in sync.
 *
 * The slider stays the single source of truth: typing a number moves it, and
 * its valueChanged is what reaches the effect.
 */
inline QSpinBox *createPercentBox(QWidget *parent, QSlider *slider)
{
    auto *box = new PercentBox(parent);
    box->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    box->setRange(slider->minimum(), slider->maximum());
    box->setSuffix(QStringLiteral("%"));
    box->setButtonSymbols(QAbstractSpinBox::NoButtons);
    box->setAlignment(Qt::AlignCenter);
    // Typing "150" must not send 1% and 15% to the screen on the way.
    box->setKeyboardTracking(false);
    box->setValue(slider->value());
    box->setAccessibleName(slider->accessibleName());
    QObject::connect(box, &QSpinBox::valueChanged, slider, &QSlider::setValue);
    QObject::connect(slider, &QSlider::valueChanged, box, &QSpinBox::setValue);
    return box;
}

} // namespace wvslider
