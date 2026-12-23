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
    }

    // The first call announces every group.
    void emitChanges(QObject& owner) {
        for (auto& group : groups_) {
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

private:
    struct Group {
        QMetaMethod signal;
        QList<QMetaProperty> properties;
        QVariantList values;
        bool known = false;
    };
    QList<Group> groups_;
};

} // namespace animehub::app

#endif // ANIMEHUB_APP_NOTIFY_SNAPSHOT_H
