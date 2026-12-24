#include "title_order.h"

#include <QCollator>

namespace animehub::util {

int compareTitles(const QString& a, const QString& b) {
    // One for each thread: a collator is made ready by its first comparison.
    thread_local const QCollator kOrder = [] {
        QCollator order(QLocale(QLocale::Spanish, QLocale::Spain));
        order.setNumericMode(true);
        return order;
    }();
    return kOrder.compare(a, b);
}

} // namespace animehub::util
