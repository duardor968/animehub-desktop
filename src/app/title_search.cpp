#include "title_search.h"

#include <QCollator>
#include <QLocale>

namespace animehub::app {
namespace {

QString joined(QString folded) {
    return folded.remove(u' ');
}

} // namespace

QString foldedTitle(const QString& text) {
    const auto decomposed = text.normalized(QString::NormalizationForm_KD).toCaseFolded();
    QString folded;
    folded.reserve(decomposed.size());
    for (const auto c : decomposed) {
        if (c.isLetterOrNumber() || c.isSurrogate()) {
            folded.append(c);
        } else if (!c.isMark() && !folded.isEmpty() && !folded.endsWith(u' ')) {
            folded.append(u' ');
        }
    }
    if (folded.endsWith(u' ')) {
        folded.chop(1);
    }
    return folded;
}

int compareTitles(const QString& a, const QString& b) {
    static const QCollator kOrder = [] {
        QCollator order(QLocale(QLocale::Spanish, QLocale::Spain));
        order.setNumericMode(true);
        return order;
    }();
    return kOrder.compare(a, b);
}

TitleSearch::TitleSearch(const QString& asked)
    : asked_(asked), folded_(foldedTitle(asked)), joined_(joined(folded_)) {}

bool TitleSearch::finds(const QString& title) const {
    if (folded_.isEmpty()) { // only signs: «!!» finds «K-On!!»
        return !asked_.isEmpty() && title.contains(asked_);
    }
    const auto folded = foldedTitle(title);
    return folded.contains(folded_) || joined(folded).startsWith(joined_);
}

} // namespace animehub::app
