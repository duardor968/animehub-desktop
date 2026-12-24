#ifndef ANIMEHUB_UTIL_TITLE_ORDER_H
#define ANIMEHUB_UTIL_TITLE_ORDER_H

#include <QString>

namespace animehub::util {

// Which of two titles goes first in a list, below 0 when it is `a`: the numbers in them by what
// they are worth, «Episode 2» before «Episode 10», and the rest by the letters of Spanish. From any
// thread.
[[nodiscard]] int compareTitles(const QString& a, const QString& b);

} // namespace animehub::util

#endif // ANIMEHUB_UTIL_TITLE_ORDER_H
