/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later

    Application stylesheet for the tray window and the per-app profile dialog.

    The sheet is generated from the live QPalette instead of hard-coded
    colours: KDE ships light and dark schemes (and Plasma can switch them at
    runtime), so a fixed "Breeze Dark" palette would break half of them.

    Two hard rules, both covered by tests/theme_style_test.cpp:

      * colours only — no url(), no image(), no file paths, so a stylesheet
        can never become a way to load external resources;
      * no per-widget setStyleSheet() calls for the theme, so a palette
        change re-polishes every widget from one place.
*/

#pragma once

#include <QColor>
#include <QPalette>
#include <QString>
#include <QStringLiteral>

#include <cmath>

namespace wvstyle {

// Linear blend between two opaque colours (amount 0 => from, 1 => to).
// Blending in C++ keeps the generated QSS free of rgba()/alpha syntax whose
// parsing differs between Qt versions and platform styles.
inline QColor blend(const QColor &from, const QColor &to, qreal amount)
{
    const qreal t = qBound<qreal>(0.0, amount, 1.0);
    return QColor::fromRgbF(from.redF() * (1.0 - t) + to.redF() * t,
                            from.greenF() * (1.0 - t) + to.greenF() * t,
                            from.blueF() * (1.0 - t) + to.blueF() * t);
}

inline qreal linearChannel(qreal value)
{
    return value <= 0.03928 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
}

inline qreal relativeLuminance(const QColor &color)
{
    return 0.2126 * linearChannel(color.redF()) + 0.7152 * linearChannel(color.greenF())
        + 0.0722 * linearChannel(color.blueF());
}

inline qreal contrastRatio(const QColor &a, const QColor &b)
{
    const qreal la = relativeLuminance(a);
    const qreal lb = relativeLuminance(b);
    return (qMax(la, lb) + 0.05) / (qMin(la, lb) + 0.05);
}

/// @p color, moved towards @p text until it reaches 3:1 on @p surface (the
/// WCAG minimum for icons).
inline QColor readableOn(const QColor &surface, const QColor &color, const QColor &text)
{
    QColor adapted = color;
    for (int step = 1; step <= 20 && contrastRatio(adapted, surface) < 3.0; ++step) {
        adapted = blend(color, text, step * 0.05);
    }
    return adapted;
}

/// Card surface used behind the tray cards (see themeColors()).
inline QColor cardColor(const QPalette &palette)
{
    return blend(palette.color(QPalette::Window), palette.color(QPalette::Base), 0.55);
}

/// Semantic channel colour (red/green/blue) before theme adaptation.
inline QColor baseChannelColor(int index)
{
    static const QColor colors[3] = {
        QColor(0xe0, 0x55, 0x55),
        QColor(0x55, 0xc2, 0x5a),
        QColor(0x5b, 0x8d, 0xef),
    };
    return colors[qBound(0, index, 2)];
}

/**
 * Every colour the sheet needs, derived once from a palette.
 *
 * The channel colours keep their hue but are blended toward the scheme's
 * foreground until they reach 4.5:1 on the card surface: the stock red/green/
 * blue read fine on Breeze Dark but fail WCAG AA for small text on a light
 * card, and these colours have to tell the R/G/B slider handles apart.
 */
struct ThemeColors
{
    QColor window;
    QColor base;
    QColor text;
    QColor buttonText;
    QColor highlight;
    QColor highlightedText;
    QColor mid;
    QColor midlight;
    QColor card;
    QColor border;
    QColor sidebar;
    QColor hover;
    QColor selection;
    QColor muted;
    QColor groove;
    QColor channel[3];
};

inline ThemeColors themeColors(const QPalette &palette)
{
    ThemeColors colors;
    colors.window = palette.color(QPalette::Window);
    colors.base = palette.color(QPalette::Base);
    colors.text = palette.color(QPalette::WindowText);
    colors.buttonText = palette.color(QPalette::ButtonText);
    colors.highlight = palette.color(QPalette::Highlight);
    colors.highlightedText = palette.color(QPalette::HighlightedText);
    colors.mid = palette.color(QPalette::Mid);
    colors.midlight = palette.color(QPalette::Midlight);

    // Card surfaces are a blend of Window and Base: darker than the window
    // in a dark scheme, lighter in a light one, so one formula serves both.
    const bool dark = colors.window.lightness() < 128;
    colors.card = cardColor(palette);
    colors.border = blend(colors.window, colors.text, dark ? 0.16 : 0.14);
    // The sidebar steps away from the window on the opposite side of the
    // cards, and the selected row keeps the normal text colour on a tint of
    // the highlight (both checked for contrast by the theme test).
    colors.sidebar = blend(colors.window, colors.text, dark ? 0.04 : 0.07);
    colors.hover = blend(colors.sidebar, colors.text, 0.07);
    colors.selection = blend(colors.sidebar, colors.highlight, dark ? 0.32 : 0.25);
    // Secondary text needs a little more foreground in a light scheme to
    // stay above 4.5:1 on the card surface (checked by the theme test).
    colors.muted = blend(colors.window, colors.text, dark ? 0.55 : 0.65);
    // The channel slider groove is a functional track, not decoration: at
    // 100% it has no fill, so the groove alone has to show where the slider
    // is. A flat 12-14% blend sat at 1.3-1.5:1 against the
    // card in real Breeze schemes, so adapt it like the switch outline
    // until it reaches WCAG 1.4.11 3:1 on the card.
    colors.groove = blend(colors.card, colors.text, dark ? 0.14 : 0.12);
    for (int step = 1; step <= 20 && contrastRatio(colors.groove, colors.card) < 3.0; ++step) {
        colors.groove = blend(colors.card, colors.text, step * 0.05);
    }

    for (int i = 0; i < 3; ++i) {
        const QColor base = baseChannelColor(i);
        QColor adapted = base;
        // 5% steps toward the foreground, capped at the foreground itself.
        for (int step = 1; step <= 20 && contrastRatio(adapted, colors.card) < 4.5; ++step) {
            adapted = blend(base, colors.text, step * 0.05);
        }
        colors.channel[i] = adapted;
    }

    return colors;
}

/**
 * Builds the whole application stylesheet from @p palette.
 *
 * Borders and secondary text are blends of the foreground colour into the
 * window, which keeps their contrast tied to the scheme instead of a fixed
 * grey. No colour is written by hand here.
 */
inline QString buildAppStyle(const QPalette &palette)
{
    const ThemeColors c = themeColors(palette);

    QString style = QStringLiteral(
        "QMainWindow, QDialog { background-color: %WINDOW%; }"

        "QLineEdit, QComboBox {"
        " background-color: %BASE%;"
        " border: 1px solid %BORDER%;"
        " border-radius: 6px;"
        " padding: 4px 8px;"
        " min-height: 22px;"
        " selection-background-color: %HIGHLIGHT%;"
        " selection-color: %HIGHLIGHTED_TEXT%;"
        "}"
        "QLineEdit:focus, QComboBox:focus { border: 1px solid %HIGHLIGHT%; }"
        "QLineEdit:disabled, QComboBox:disabled { color: %MUTED%; }"

        "QCheckBox { spacing: 8px; }"
        "QLabel[wvHint=\"true\"] { color: %MUTED%; }"

        // Main window: sidebar, pages and cards. Cards are plain frames with
        // their title inside; the sidebar takes the scheme's button surface.
        "QWidget#wvSidebar { background-color: %SIDEBAR%; }"
        "QListWidget#wvNav { background: transparent; border: none; padding: 0px; }"
        "QListWidget#wvNav::item { padding: 8px 10px; border: 1px solid transparent; border-radius: 6px; margin: 1px 0px; }"
        "QListWidget#wvNav::item:hover { background-color: %HOVER%; }"
        "QListWidget#wvNav::item:selected {"
        " background-color: %SELECTION%;"
        " border-color: %HIGHLIGHT%;"
        " color: %TEXT%;"
        "}"
        "QFrame[wvCard=\"true\"] {"
        " background-color: %CARD%;"
        " border: 1px solid %BORDER%;"
        " border-radius: 8px;"
        "}"
        "QFrame[wvLine=\"true\"] { background-color: %BORDER%; border: none; }"
        "QLabel[wvState=\"on\"] { color: %GOOD%; }"
        "QLabel[wvState=\"off\"] { color: %MUTED%; }"
        "QLabel[wvState=\"missing\"] { color: %BAD%; }"
        "QListWidget#wvProfiles { background-color: %CARD%; border: 1px solid %BORDER%; border-radius: 8px; padding: 1px; }"
        "QListWidget#wvProfiles::item, QListWidget#wvProfiles::item:selected {"
        " padding: 0px; background: transparent;"
        "}"

        // Editable percentage next to a slider.
        "QSpinBox {"
        " background-color: %BASE%;"
        " border: 1px solid %BORDER%;"
        " border-radius: 6px;"
        " padding: 0px 4px;"
        " selection-background-color: %HIGHLIGHT%;"
        " selection-color: %HIGHLIGHTED_TEXT%;"
        "}"
        "QSpinBox:focus { border: 1px solid %HIGHLIGHT%; }"
        "QSpinBox:disabled { color: %MUTED%; }"

        // Compact clear action for the shortcut field.
        // The transparent border keeps the focus ring from changing the
        // button's size hint when the user tabs into it.
        "QToolButton[wvClear=\"true\"] { border: 1px solid transparent; border-radius: 4px; padding: 3px; }"
        "QToolButton[wvClear=\"true\"]::menu-indicator { image: none; width: 0px; }"
        "QToolButton[wvClear=\"true\"]:hover { background-color: %MIDLIGHT%; }"
        "QToolButton[wvClear=\"true\"]:pressed { background-color: %MID%; }"
        "QToolButton[wvClear=\"true\"]:focus { border: 1px solid %HIGHLIGHT%; }"

        // Circular per-slider reset button (see tray/resetbutton_p.h). The
        // marker property is what keeps other QToolButtons native.
        "QToolButton[wvReset=\"true\"] {"
        " border: 1px solid %MID%;"
        " border-radius: 9px;"
        " padding: 0px;"
        " font-size: 11px;"
        " color: %BUTTON_TEXT%;"
        "}"
        "QToolButton[wvReset=\"true\"]:hover { background-color: %MIDLIGHT%; }"
        "QToolButton[wvReset=\"true\"]:pressed { background-color: %MID%; }"
        "QToolButton[wvReset=\"true\"]:focus { border: 1px solid %HIGHLIGHT%; }");

    style.replace(QStringLiteral("%WINDOW%"), c.window.name());
    style.replace(QStringLiteral("%CARD%"), c.card.name());
    style.replace(QStringLiteral("%BORDER%"), c.border.name());
    style.replace(QStringLiteral("%MUTED%"), c.muted.name());
    style.replace(QStringLiteral("%SIDEBAR%"), c.sidebar.name());
    style.replace(QStringLiteral("%HOVER%"), c.hover.name());
    style.replace(QStringLiteral("%SELECTION%"), c.selection.name());
    style.replace(QStringLiteral("%TEXT%"), c.text.name());
    style.replace(QStringLiteral("%GOOD%"), c.channel[1].name());
    style.replace(QStringLiteral("%BAD%"), c.channel[0].name());
    style.replace(QStringLiteral("%BASE%"), c.base.name());
    style.replace(QStringLiteral("%HIGHLIGHTED_TEXT%"), c.highlightedText.name());
    style.replace(QStringLiteral("%HIGHLIGHT%"), c.highlight.name());
    style.replace(QStringLiteral("%MIDLIGHT%"), c.midlight.name());
    style.replace(QStringLiteral("%MID%"), c.mid.name());
    style.replace(QStringLiteral("%BUTTON_TEXT%"), c.buttonText.name());
    return style;
}

} // namespace wvstyle
