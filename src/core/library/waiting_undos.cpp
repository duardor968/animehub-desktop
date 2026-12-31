#include "waiting_undos.h"

#include "library_service.h"

#include <algorithm>
#include <utility>

namespace animehub::library {

WaitingUndos::WaitingUndos(LibraryService& library) : library_(library) {}

void WaitingUndos::bringBack(Undo undo) {
    const auto id = ++last_id_;
    entries_.append({.id = id, .undo = std::move(undo)});
    look(id, true);
    if (const auto entry = std::ranges::find(entries_, id, &Entry::id); entry != entries_.end()) {
        entry->late = true;
        emit delayed();
    }
}

void WaitingUndos::lookAgain() {
    QList<quint64> away;
    for (const auto& entry : std::as_const(entries_)) {
        if (entry.why) {
            away.append(entry.id);
        }
    }
    for (const auto id : std::as_const(away)) {
        look(id, false);
    }
}

void WaitingUndos::look(quint64 id, bool asked) {
    const auto entry = std::ranges::find(entries_, id, &Entry::id);
    if (entry == entries_.end()) {
        return;
    }
    if (!entry->undo.who) {
        entries_.erase(entry);
        tell();
        return;
    }
    library_.ask({.who = entry->undo.who,
                  .what = QStringLiteral("undo %1").arg(id),
                  .paths = {.files = entry->undo.files},
                  .act = [this, id] { answered(id); },
                  .asked = asked});
}

void WaitingUndos::answered(quint64 id) {
    const auto entry = std::ranges::find(entries_, id, &Entry::id);
    if (entry == entries_.end()) {
        return; // given up meanwhile
    }
    entry->why = library_.awayOf(entry->undo.files);
    if (entry->why) {
        tell();
        return;
    }
    const auto done = std::move(*entry);
    entries_.erase(entry);
    tell();
    if (done.undo.back() && done.late) {
        emit undone(done.undo.text);
    }
}

WaitingUndos::Entries::const_iterator WaitingUndos::lastAway() const {
    const auto away = std::ranges::find_if(entries_.crbegin(), entries_.crend(),
                                           [](const Entry& e) { return e.why && e.undo.who; });
    return away == entries_.crend() ? entries_.cend() : std::prev(away.base());
}

std::optional<WaitingUndos::Waiting> WaitingUndos::last() const {
    const auto entry = lastAway();
    return entry == entries_.cend()
               ? std::nullopt
               : std::optional(Waiting{.text = entry->undo.text, .why = *entry->why});
}

void WaitingUndos::tryLast() {
    if (const auto entry = lastAway(); entry != entries_.cend()) {
        look(entry->id, true);
    }
}

void WaitingUndos::giveUpLast() {
    if (const auto entry = lastAway(); entry != entries_.cend()) {
        entries_.erase(entry);
        tell();
    }
}

void WaitingUndos::tell() {
    if (auto now = last(); now != told_) {
        told_ = std::move(now);
        emit lastChanged();
    }
}

} // namespace animehub::library
