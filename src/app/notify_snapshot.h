#ifndef ANIMEHUB_APP_NOTIFY_SNAPSHOT_H
#define ANIMEHUB_APP_NOTIFY_SNAPSHOT_H

#include <QList>
#include <QMetaMethod>
#include <QMetaProperty>
#include <QObject>
#include <QVariantList>

#include <algorithm>
#include <initializer_list>
#include <iterator>
#include <string_view>

namespace animehub::app {

// Emits the NOTIFY signal of each group of properties whose values changed since the last
// call, so a binding only re-evaluates when what it reads changed. The groups are the class's
// own properties (`meta`), by their NOTIFY signal; `skip` names the signals the owner emits itself.
// An owner that knows which groups an event can change reads only those (`mask`).
class NotifySnapshot {
public:
    explicit NotifySnapshot(const QMetaObject& meta,
                            std::initializer_list<std::string_view> skip = {}) {
        for (int index = meta.propertyOffset(); index < meta.propertyCount(); ++index) {
            const auto property = meta.property(index);
            if (property.isConstant() || !property.hasNotifySignal()) {
                continue;
            }
            const auto signal = property.notifySignal();
            const std::string_view name(signal.name().constData());
            if (std::ranges::find(skip, name) != skip.end()) {
                continue;
            }
            auto group = std::ranges::find(groups_, signal.methodIndex(), [](const Group& group) {
                return group.signal.methodIndex();
            });
            if (group == groups_.end()) {
                groups_.append({.signal = signal});
                group = std::prev(groups_.end());
            }
            group->properties.append(property);
        }
        Q_ASSERT(groups_.size() <= 64);
    }

    // The groups of these NOTIFY signals, to name what an event can change.
    template <typename... Signals> [[nodiscard]] quint64 mask(Signals... notify) const {
        return (bit(QMetaMethod::fromSignal(notify)) | ...);
    }

    // Reads the groups in `groups` (all by default) and announces those that changed; a group
    // read for the first time is announced.
    void emitChanges(QObject& owner, quint64 groups = ~quint64{0}) {
        for (qsizetype index = 0; index < groups_.size(); ++index) {
            if (!(groups & (quint64{1} << index))) {
                continue;
            }
            auto& group = groups_[index];
            ++group.reads;
            QVariantList values;
            values.reserve(group.properties.size());
            for (const auto& property : std::as_const(group.properties)) {
                values.append(property.read(&owner));
            }
            if (group.known && values == group.values) {
                continue;
            }
            group.known = true;
            group.values = std::move(values);
            group.signal.invoke(&owner, Qt::DirectConnection);
        }
    }

    // How many times the group of `notify` was read, for probes.
    template <typename Signal> [[nodiscard]] int reads(Signal notify) const {
        const auto index = indexOf(QMetaMethod::fromSignal(notify));
        return index < 0 ? 0 : groups_[index].reads;
    }

private:
    struct Group {
        QMetaMethod signal;
        QList<QMetaProperty> properties;
        QVariantList values;
        bool known = false;
        int reads = 0;
    };

    [[nodiscard]] qsizetype indexOf(const QMetaMethod& signal) const {
        const auto found = std::ranges::find(groups_, signal.methodIndex(), [](const Group& group) {
            return group.signal.methodIndex();
        });
        return found == groups_.end() ? -1 : std::distance(groups_.begin(), found);
    }

    [[nodiscard]] quint64 bit(const QMetaMethod& signal) const {
        const auto index = indexOf(signal);
        Q_ASSERT_X(index >= 0, "NotifySnapshot::mask", "not the NOTIFY signal of a group");
        return index < 0 ? 0 : quint64{1} << index;
    }

    QList<Group> groups_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_NOTIFY_SNAPSHOT_H
