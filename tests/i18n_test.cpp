/*
    SPDX-FileCopyrightText: 2026 machadex

    SPDX-License-Identifier: GPL-2.0-or-later
*/

// Versioned guarantees for the interface translations: which catalog a
// language list selects, and that every shipped catalog is complete and
// keeps the placeholders and markup of the English source.

#include "i18n_p.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QXmlStreamReader>

#include <cstdio>

static int s_failures = 0;

static void checkCatalog(const QStringList &languages, const char *expected)
{
    const QString actual = wvi18n::catalogFor(languages);
    if (actual != QLatin1String(expected)) {
        std::fprintf(stderr, "FAIL catalogFor(%s) -> '%s', expected '%s'\n",
                     qPrintable(languages.join(QLatin1Char(','))), qPrintable(actual), expected);
        ++s_failures;
    }
}

static void checkChoice(const QString &choice, const QStringList &languages, const char *expected)
{
    const QString actual = wvi18n::catalogForChoice(choice, languages);
    if (actual != QLatin1String(expected)) {
        std::fprintf(stderr, "FAIL catalogForChoice(%s) -> '%s', expected '%s'\n",
                     qPrintable(choice), qPrintable(actual), expected);
        ++s_failures;
    }
}

/** %1-style placeholders and HTML tags, order-independent. */
static QStringList markers(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("%\\d|<[^>]+>"));
    QStringList found;
    for (auto it = re.globalMatch(text); it.hasNext();) {
        found << it.next().captured();
    }
    found.sort();
    return found;
}

static void checkFile(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "FAIL cannot open %s\n", qPrintable(path));
        ++s_failures;
        return;
    }
    QXmlStreamReader xml(&file);
    QString source;
    int messages = 0;
    while (!xml.atEnd()) {
        if (xml.readNext() != QXmlStreamReader::StartElement) {
            continue;
        }
        if (xml.name() == QLatin1String("source")) {
            source = xml.readElementText();
        } else if (xml.name() == QLatin1String("translation")) {
            const QString type = xml.attributes().value(QLatin1String("type")).toString();
            const QString text = xml.readElementText();
            if (type == QLatin1String("vanished") || type == QLatin1String("obsolete")) {
                continue;
            }
            ++messages;
            if (!type.isEmpty() || text.isEmpty() || markers(text) != markers(source)) {
                std::fprintf(stderr, "FAIL %s: unfinished or mismatched: %s\n",
                             qPrintable(path), qPrintable(source));
                ++s_failures;
            }
        }
    }
    if (xml.hasError() || messages == 0) {
        std::fprintf(stderr, "FAIL %s: %d messages, %s\n", qPrintable(path), messages,
                     qPrintable(xml.errorString()));
        ++s_failures;
    }
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    checkCatalog({QStringLiteral("pt-BR"), QStringLiteral("pt")}, "pt_BR");
    checkCatalog({QStringLiteral("pt-PT")}, "pt_BR");
    checkCatalog({QStringLiteral("zh-CN")}, "zh_CN");
    checkCatalog({QStringLiteral("zh-SG")}, "zh_CN");
    checkCatalog({QStringLiteral("zh-TW"), QStringLiteral("zh-Hant-TW")}, "");
    checkCatalog({QStringLiteral("en-US"), QStringLiteral("pt-BR")}, "");
    checkCatalog({QStringLiteral("ja-JP"), QStringLiteral("pt-BR")}, "pt_BR");
    checkCatalog({QStringLiteral("de-DE")}, "");
    checkCatalog({QStringLiteral("C")}, "");
    checkCatalog({}, "");

    const QStringList portuguese{QStringLiteral("pt-BR")};
    checkChoice(QStringLiteral("en"), portuguese, "");
    checkChoice(QStringLiteral("zh_CN"), portuguese, "zh_CN");
    checkChoice(QStringLiteral("pt_BR"), {QStringLiteral("en-US")}, "pt_BR");
    checkChoice(QString(), portuguese, "pt_BR");
    checkChoice(QStringLiteral("nonsense"), portuguese, "pt_BR");

    const QDir dir(QStringLiteral(WV_TRANSLATIONS_DIR));
    const QStringList files = dir.entryList({QStringLiteral("*.ts")}, QDir::Files);
    if (files.size() != 2) {
        std::fprintf(stderr, "FAIL expected 2 catalogs, found %d\n", int(files.size()));
        ++s_failures;
    }
    for (const QString &name : files) {
        checkFile(dir.filePath(name));
    }

    if (s_failures == 0) {
        std::printf("i18n_test: all checks passed\n");
    }
    return s_failures == 0 ? 0 : 1;
}
