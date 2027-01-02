#include "card_model.h"

#include <QSet>

#include <algorithm>

namespace animehub::app {
namespace {

QList<int> diffRoles(const Card& a, const Card& b) {
    QList<int> roles;
    if (a.slug != b.slug) {
        roles.append(CardModel::SlugRole);
    }
    if (a.title != b.title) {
        roles.append(CardModel::TitleRole);
        roles.append(Qt::DisplayRole);
    }
    if (a.posterUrl != b.posterUrl) {
        roles.append(CardModel::PosterRole);
    }
    if (a.caption != b.caption) {
        roles.append(CardModel::CaptionRole);
    }
    if (a.brief != b.brief) {
        roles.append(CardModel::BriefRole);
    }
    if (a.progress != b.progress) {
        roles.append(CardModel::ProgressRole);
    }
    if (a.episode != b.episode) {
        roles.append(CardModel::EpisodeRole);
    }
    if (a.fresh != b.fresh) {
        roles.append(CardModel::FreshRole);
    }
    if (a.action != b.action) {
        roles.append(CardModel::ActionRole);
    }
    if (a.actionText != b.actionText) {
        roles.append(CardModel::ActionTextRole);
    }
    return roles;
}

template <typename KeyOf> bool hasUniqueKeys(const QList<Card>& cards, KeyOf key_of) {
    QSet<QString> seen;
    seen.reserve(cards.size());
    for (const auto& card : cards) {
        const auto key = key_of(card);
        if (seen.contains(key)) {
            return false;
        }
        seen.insert(key);
    }
    return true;
}

} // namespace

void CardModel::setCards(QList<Card> cards) {
    const auto previous_count = cards_.size();
    const auto reconcile_with = [this, &cards](auto key_of) {
        QSet<QString> wanted;
        wanted.reserve(cards.size());
        for (const auto& card : cards) {
            wanted.insert(key_of(card));
        }
        for (qsizetype i = cards_.size() - 1; i >= 0;) {
            if (wanted.contains(key_of(cards_[i]))) {
                --i;
                continue;
            }
            qsizetype first = i;
            while (first > 0 && !wanted.contains(key_of(cards_[first - 1]))) {
                --first;
            }
            beginRemoveRows({}, static_cast<int>(first), static_cast<int>(i));
            cards_.remove(first, i - first + 1);
            endRemoveRows();
            i = first - 1;
        }

        QSet<QString> in_current;
        in_current.reserve(cards_.size());
        for (const auto& card : cards_) {
            in_current.insert(key_of(card));
        }

        for (qsizetype i = 0; i < cards.size();) {
            const auto key = key_of(cards[i]);
            if (i < cards_.size() && key_of(cards_[i]) == key) {
                if (const auto roles = diffRoles(cards_[i], cards[i]); !roles.isEmpty()) {
                    cards_[i] = cards[i];
                    const auto idx = index(static_cast<int>(i));
                    emit dataChanged(idx, idx, roles);
                }
                ++i;
                continue;
            }
            if (!in_current.contains(key)) {
                qsizetype last = i;
                while (last + 1 < cards.size() && !in_current.contains(key_of(cards[last + 1]))) {
                    ++last;
                }
                beginInsertRows({}, static_cast<int>(i), static_cast<int>(last));
                cards_.reserve(cards_.size() + (last - i + 1));
                for (qsizetype k = i; k <= last; ++k) {
                    cards_.insert(k, cards[k]);
                    in_current.insert(key_of(cards[k]));
                }
                endInsertRows();
                i = last + 1;
                continue;
            }
            qsizetype found = -1;
            for (qsizetype j = i + 1; j < cards_.size(); ++j) {
                if (key_of(cards_[j]) == key) {
                    found = j;
                    break;
                }
            }
            if (found > i) {
                beginMoveRows({}, static_cast<int>(found), static_cast<int>(found), {},
                              static_cast<int>(i));
                cards_.move(found, i);
                endMoveRows();
                if (const auto roles = diffRoles(cards_[i], cards[i]); !roles.isEmpty()) {
                    cards_[i] = cards[i];
                    const auto idx = index(static_cast<int>(i));
                    emit dataChanged(idx, idx, roles);
                }
            }
            ++i;
        }
    };

    const auto by_slug = [](const Card& card) { return card.slug; };
    const auto by_slug_and_episode = [](const Card& card) {
        return card.slug + QLatin1Char('\x1f') + QString::number(card.episode, 'g', 15);
    };

    if (hasUniqueKeys(cards_, by_slug) && hasUniqueKeys(cards, by_slug)) {
        reconcile_with(by_slug);
    } else if (hasUniqueKeys(cards_, by_slug_and_episode) &&
               hasUniqueKeys(cards, by_slug_and_episode)) {
        reconcile_with(by_slug_and_episode);
    } else if (cards.size() == cards_.size() &&
               std::ranges::equal(cards, cards_, {}, &Card::slug, &Card::slug)) {
        for (qsizetype i = 0; i < cards_.size(); ++i) {
            if (const auto roles = diffRoles(cards_[i], cards[i]); !roles.isEmpty()) {
                cards_[i] = cards[i];
                const auto idx = index(static_cast<int>(i));
                emit dataChanged(idx, idx, roles);
            }
        }
    } else {
        beginResetModel();
        cards_ = std::move(cards);
        endResetModel();
    }

    if (cards_.size() != previous_count) {
        emit countChanged();
    }
}

void CardModel::append(const QList<Card>& cards) {
    if (cards.isEmpty()) {
        return;
    }
    beginInsertRows({}, static_cast<int>(cards_.size()),
                    static_cast<int>(cards_.size() + cards.size()) - 1);
    cards_.append(cards);
    endInsertRows();
    emit countChanged();
}

int CardModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(cards_.size());
}

QVariant CardModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= cards_.size()) {
        return {};
    }
    const auto& card = cards_.at(index.row());
    switch (role) {
    case SlugRole:
        return card.slug;
    case TitleRole:
    case Qt::DisplayRole:
        return card.title;
    case PosterRole:
        return card.posterUrl;
    case CaptionRole:
        return card.caption;
    case BriefRole:
        return card.brief;
    case ProgressRole:
        return card.progress;
    case EpisodeRole:
        return card.episode;
    case FreshRole:
        return card.fresh;
    case ActionRole:
        return card.action;
    case ActionTextRole:
        return card.actionText;
    default:
        return {};
    }
}

QHash<int, QByteArray> CardModel::roleNames() const {
    static const QHash<int, QByteArray> kRoles{
        {SlugRole, "slug"},        {TitleRole, "title"},
        {PosterRole, "posterUrl"}, {CaptionRole, "caption"},
        {BriefRole, "brief"},      {ProgressRole, "progress"},
        {EpisodeRole, "episode"},  {FreshRole, "fresh"},
        {ActionRole, "action"},    {ActionTextRole, "actionText"},
    };
    return kRoles;
}

} // namespace animehub::app
