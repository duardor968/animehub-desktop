#ifndef ANIMEHUB_APP_ROW_RECONCILE_H
#define ANIMEHUB_APP_ROW_RECONCILE_H

#include <QList>
#include <QModelIndex>
#include <QSet>

#include <utility>

namespace animehub::app {

// Turns the rows of a list model into others with the fewest row signals, so a view keeps its
// scroll, its current row and its delegates. The model befriends it. Every key is unique.
struct RowReconcile {
    template <class Model, class Row, class KeyOf, class ChangedRoles>
    static void apply(Model& model, QList<Row>& rows, const QList<Row>& next, KeyOf key_of,
                      ChangedRoles changed_roles) {
        using Key = decltype(key_of(next.first()));
        QSet<Key> wanted;
        wanted.reserve(next.size());
        for (const auto& row : next) {
            wanted.insert(key_of(row));
        }
        for (qsizetype last = rows.size() - 1; last >= 0;) {
            if (wanted.contains(key_of(rows[last]))) {
                --last;
                continue;
            }
            auto first = last;
            while (first > 0 && !wanted.contains(key_of(rows[first - 1]))) {
                --first;
            }
            model.beginRemoveRows({}, static_cast<int>(first), static_cast<int>(last));
            rows.remove(first, last - first + 1);
            model.endRemoveRows();
            last = first - 1;
        }
        QSet<Key> present;
        present.reserve(rows.size());
        for (const auto& row : std::as_const(rows)) {
            present.insert(key_of(row));
        }
        for (qsizetype i = 0; i < next.size();) {
            const auto key = key_of(next[i]);
            if (!present.contains(key)) {
                auto last = i;
                while (last + 1 < next.size() && !present.contains(key_of(next[last + 1]))) {
                    ++last;
                }
                model.beginInsertRows({}, static_cast<int>(i), static_cast<int>(last));
                for (auto row = i; row <= last; ++row) {
                    rows.insert(row, next[row]);
                }
                model.endInsertRows();
                i = last + 1;
                continue;
            }
            auto at = i;
            while (key_of(rows[at]) != key) {
                ++at;
            }
            if (at != i) {
                model.beginMoveRows({}, static_cast<int>(at), static_cast<int>(at), {},
                                    static_cast<int>(i));
                rows.move(at, i);
                model.endMoveRows();
            }
            if (const QList<int> roles = changed_roles(rows[i], next[i]); !roles.isEmpty()) {
                rows[i] = next[i];
                const auto index = model.index(static_cast<int>(i));
                emit model.dataChanged(index, index, roles);
            }
            ++i;
        }
    }
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_ROW_RECONCILE_H
