#ifndef ANIMEHUB_APP_TITLE_SEARCH_H
#define ANIMEHUB_APP_TITLE_SEARCH_H

#include <QString>

namespace animehub::app {

// A title, or what is typed to find one, as every search compares them: its letters and digits,
// without accents, case or width, one space where anything else was. «Ryū» is "ryu" and «Re:Zero»
// is "re zero".
[[nodiscard]] QString foldedTitle(const QString& text);

// Which of two titles goes first in a list, below 0 when it is `a`: the numbers in them by what
// they are worth, «Episode 2» before «Episode 10», and the rest by the letters of Spanish.
[[nodiscard]] int compareTitles(const QString& a, const QString& b);

// Whether a title is among those that `asked` finds: it holds those letters as they were typed, or
// begins with them however its words are joined («rezero» finds «Re:Zero»).
class TitleSearch {
public:
    TitleSearch() = default;
    explicit TitleSearch(const QString& asked);

    [[nodiscard]] bool finds(const QString& title) const;

private:
    QString asked_;
    QString folded_;
    QString joined_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_TITLE_SEARCH_H
