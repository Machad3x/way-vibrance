/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later

    Interface language selection. Header-only so tests/i18n_test.cpp checks
    the same rules the tray ships.
*/

#pragma once

#include <QCoreApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QString>
#include <QStringList>
#include <QTranslator>

namespace wvi18n
{

/**
 * Catalog for the user's ordered language preferences, or an empty string
 * for the built-in English.
 *
 * QTranslator::load(QLocale) is not enough: English has no catalog, so for
 * "English, then Portuguese" it would skip English and load Portuguese.
 */
inline QString catalogFor(const QStringList &uiLanguages)
{
    for (const QString &name : uiLanguages) {
        const QLocale locale(name);
        switch (locale.language()) {
        case QLocale::C:
        case QLocale::English:
            return QString();
        case QLocale::Portuguese:
            return QStringLiteral("pt_BR"); // the only Portuguese catalog
        case QLocale::Chinese:
            // Traditional Chinese has no catalog; try the next preference.
            if (locale.script() == QLocale::SimplifiedHanScript) {
                return QStringLiteral("zh_CN");
            }
            break;
        default:
            break;
        }
    }
    return QString();
}

/** Values of the Language setting; anything else follows the system. */
inline QStringList languageChoices()
{
    return {QStringLiteral("en"), QStringLiteral("pt_BR"), QStringLiteral("zh_CN")};
}

/** Catalog for the Language setting, falling back to the system's languages. */
inline QString catalogForChoice(const QString &choice, const QStringList &uiLanguages)
{
    return languageChoices().contains(choice) ? catalogFor({choice}) : catalogFor(uiLanguages);
}

/** Installs the app catalog plus Qt's own (OK, Cancel, Apply…). */
inline void installTranslators(QCoreApplication *app, const QString &choice)
{
    const QString catalog = catalogForChoice(choice, QLocale::system().uiLanguages());
    if (catalog.isEmpty()) {
        return;
    }
    // Not embedded: comes from the distro's Qt translations package, and
    // without it those buttons stay in English.
    auto *qt = new QTranslator(app);
    if (qt->load(QStringLiteral("qtbase_") + catalog,
                 QLibraryInfo::path(QLibraryInfo::TranslationsPath))) {
        QCoreApplication::installTranslator(qt);
    }
    auto *own = new QTranslator(app);
    if (own->load(QStringLiteral(":/i18n/wayvibrance_") + catalog)) {
        QCoreApplication::installTranslator(own);
    }
}

} // namespace wvi18n
