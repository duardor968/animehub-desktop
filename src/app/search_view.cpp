#include "search_view.h"

#include "catalog_view.h"
#include "display.h"
#include "row_reconcile.h"
#include "title_search.h"

#include <QVarLengthArray>

#include <algorithm>
#include <bit>

namespace animehub::app {
namespace {

constexpr int kLibraryRows = 6;
constexpr int kCatalogRows = 8;
constexpr int kActionRows = 5;
constexpr int kRecentRows = 6;
// With this many matches as written, nobody is looking for a typo's.
constexpr int kEnough = 5;
constexpr int kAskFrom = 2; // letters, as the API takes them
constexpr auto kTypingPause = std::chrono::milliseconds(250);
constexpr qint64 kAnswerLifeMs = 10 * 60'000;
constexpr qsizetype kAnswersKept = 64;
constexpr int kExact = 1000;
constexpr int kLooseTop = 300;

const auto kSearchCatalog = QStringLiteral("catalog.search");
const auto kToggleQueue = QStringLiteral("queue.toggle");

// Edits between two words, a swap of neighbours being one; stops counting past `limit`.
int distance(QStringView a, QStringView b, int limit) {
    const auto columns = b.size() + 1;
    if (std::abs(a.size() - b.size()) > limit) {
        return limit + 1;
    }
    // On the stack for any word: this runs thousands of times a letter typed.
    QVarLengthArray<int, 128> cells(3 * columns);
    int* before = cells.data();
    int* previous = before + columns;
    int* row = previous + columns;
    for (qsizetype j = 0; j < columns; ++j) {
        previous[j] = static_cast<int>(j);
    }
    for (qsizetype i = 1; i <= a.size(); ++i) {
        row[0] = static_cast<int>(i);
        int best = row[0];
        for (qsizetype j = 1; j < columns; ++j) {
            const bool same = a[i - 1] == b[j - 1];
            row[j] = std::min({previous[j] + 1, row[j - 1] + 1, previous[j - 1] + !same});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
                row[j] = std::min(row[j], before[j - 2] + 1);
            }
            best = std::min(best, row[j]);
        }
        if (best > limit) {
            return limit + 1;
        }
        std::swap(before, previous);
        std::swap(previous, row);
    }
    return previous[columns - 1];
}

// Written without spaces between its words (Japanese, Chinese): one may start anywhere.
bool unspaced(const QString& word) {
    return std::ranges::any_of(word, [](QChar c) {
        const auto script = c.script();
        return c.isSurrogate() || script == QChar::Script_Han || script == QChar::Script_Hiragana ||
               script == QChar::Script_Katakana;
    });
}

int typosAllowed(qsizetype letters) {
    return letters >= 8 ? 2 : letters >= 4 ? 1 : 0;
}

// The letters of a word, a bit for each: two may share one.
quint64 lettersOf(QStringView word) {
    quint64 letters = 0;
    for (const auto letter : word) {
        letters |= quint64(1) << (letter.unicode() % 64);
    }
    return letters;
}

// The typos in `asked` for it to be, or to begin, one of `words`, of these `letters`; none when it
// cannot be.
std::optional<int> typos(const QString& asked, const QStringList& words,
                         const QList<quint64>& letters) {
    const int limit = typosAllowed(asked.size());
    const auto own = lettersOf(asked);
    std::optional<int> fewest;
    for (qsizetype at = 0; at < words.size(); ++at) {
        const auto& word = words[at];
        if (word.startsWith(asked)) {
            return 0;
        }
        // Each letter it does not have is a typo: most words end here.
        if (limit == 0 || std::popcount(own & ~letters[at]) > limit) {
            continue;
        }
        int found = distance(asked, word, limit);
        if (word.size() > asked.size()) { // still being typed
            found = std::min(found, distance(asked, QStringView(word).first(asked.size()), limit));
        }
        if (found <= limit && (!fewest || found < *fewest)) {
            fewest = found;
        }
    }
    return fewest;
}

} // namespace

SearchView::SearchView(api::ApiClient& api, const LibraryModel& library,
                       std::function<QString()> queue_action, std::function<bool()> anilist,
                       std::function<QVariantList()> genres, QObject* parent)
    : QAbstractListModel(parent), api_(api), library_(library),
      queue_action_(std::move(queue_action)), anilist_(std::move(anilist)),
      catalog_genres_(std::move(genres)) {
    debounce_.setSingleShot(true);
    for (const auto& action : actions()) {
        actions_.append({action.id, action.title, nameOf(action.title), nameOf(action.words)});
    }
    connect(&debounce_, &QTimer::timeout, this, &SearchView::askCatalog);
    connect(&library_, &LibraryModel::entriesChanged, this, [this] { index_stale_ = true; });
}

SearchView::Name SearchView::nameOf(const QString& text) {
    Name name{.text = foldedTitle(text)};
    name.tokens = name.text.split(u' ', Qt::SkipEmptyParts);
    name.compact = name.tokens.join(QString());
    for (const auto& token : std::as_const(name.tokens)) {
        name.letters.append(lettersOf(token));
    }
    return name;
}

// Between two equally good, the shorter one says less besides what was asked.
int SearchView::lengthOf(const Name& name) {
    return static_cast<int>(std::min<qsizetype>(name.text.size(), 90)) / 2;
}

int SearchView::score(const Name& asked, const Name& name) {
    if (asked.text.isEmpty() || name.text.isEmpty()) {
        return 0;
    }
    if (name.compact == asked.compact) {
        return kExact;
    }
    const int length = lengthOf(name);
    if (name.text.startsWith(asked.text)) {
        return 900 - length;
    }
    if (name.compact.startsWith(asked.compact)) { // "rezero" is "Re:Zero"
        return 800 - length;
    }
    for (auto at = name.text.indexOf(asked.text); at > 0;
         at = name.text.indexOf(asked.text, at + 1)) {
        if (name.text[at - 1] == u' ') {
            return 700 - length;
        }
    }
    const auto begins = [&name](const QString& word) {
        return std::ranges::any_of(
                   name.tokens, [&word](const QString& token) { return token.startsWith(word); }) ||
               (unspaced(word) && name.compact.contains(word));
    };
    if (std::ranges::all_of(asked.tokens, begins)) {
        return 600 - length;
    }
    if ((asked.compact.size() >= 3 || unspaced(asked.compact)) &&
        name.compact.contains(asked.compact)) {
        return 500 - length;
    }
    return 0;
}

int SearchView::looseScore(const Name& asked, const Name& name) {
    if (asked.text.isEmpty() || name.text.isEmpty()) {
        return 0;
    }
    const int length = lengthOf(name);
    int all = 0;
    for (const auto& word : asked.tokens) {
        const auto found = typos(word, name.tokens, name.letters);
        if (!found) {
            // Two words written as one, or one as two.
            const int limit = typosAllowed(asked.compact.size());
            const int whole = limit == 0 ? 1 : distance(asked.compact, name.compact, limit);
            return whole <= limit ? kLooseTop - 40 * whole - length : 0;
        }
        all += *found;
    }
    return std::max(1, kLooseTop - 40 * all - length);
}

void SearchView::readTitles() {
    if (!std::exchange(index_stale_, false)) {
        return;
    }
    const auto& entries = library_.entries();
    works_.clear();
    works_.reserve(entries.size());
    for (int i = 0; i < entries.size(); ++i) {
        works_.append({.entry = i,
                       .title = nameOf(entries[i].title),
                       .alternative = nameOf(entries[i].alternativeTitle)});
    }
    franchises_.clear();
    for (const auto& group : library_.franchises()) {
        Franchise franchise{.id = group.id, .title = group.title, .name = nameOf(group.title)};
        for (const auto& slug : group.members) {
            const auto* entry = library_.entryFor(slug);
            if (!entry || entry->archived) {
                continue;
            }
            franchise.works.append(slug);
            if (franchise.posterUrl.isEmpty()) {
                franchise.posterUrl = entry->posterUrl;
            }
        }
        if (franchise.works.size() > 1) { // of one, it is that one
            franchises_.append(franchise);
        }
    }
    library_genres_.clear();
    for (const auto& entry : entries) {
        for (const auto& part : entry.genres.split(u',', Qt::SkipEmptyParts)) {
            const auto name = part.trimmed();
            library_genres_.insert(foldedTitle(name).replace(u' ', u'-'), name);
        }
    }
    library_genres_.remove({});
    genres_stale_ = true;
}

SearchView::Row SearchView::rowOf(const library::LibraryEntry& entry, Section section) const {
    return {.section = section,
            .id = entry.slug,
            .title = entry.title,
            .detail = entry.archived ? QStringLiteral("Archivo") : LibraryModel::captionOf(entry),
            .posterUrl = entry.posterUrl,
            .owned = true};
}

SearchView::Row SearchView::rowOf(const api::AnimeSummary& anime) const {
    return {.section = Section::Catalog,
            .id = anime.slug,
            .title = anime.title,
            .detail = CatalogView::captionOf(anime),
            .posterUrl = anime.posterUrl};
}

QList<SearchView::Row> SearchView::libraryRows(const Name& asked) {
    readTitles();
    struct Found {
        int score = 0;
        const library::LibraryEntry* entry = nullptr;
        bool alternative = false;
        const Franchise* franchise = nullptr; // it, and no entry
    };
    const auto& entries = library_.entries();
    QList<Found> found;
    const auto look = [&](const Work& work, const auto& scored) {
        const int title = scored(asked, work.title);
        const int alternative = scored(asked, work.alternative);
        const int best = std::max(title, alternative - (alternative < kExact ? 10 : 0));
        if (best > 0) {
            found.append({.score = best,
                          .entry = &entries[work.entry],
                          .alternative = alternative > title && title < kExact});
        }
        return best > 0;
    };
    QList<const Work*> others;
    for (const auto& work : std::as_const(works_)) {
        if (!look(work, &SearchView::score)) {
            others.append(&work);
        }
    }
    if (found.size() < kEnough) {
        for (const auto* work : std::as_const(others)) {
            look(*work, &SearchView::looseScore);
        }
    }
    // A franchise goes above its works: by its own name, or by that of two of them.
    QHash<QString, int> found_works;
    for (const auto& match : std::as_const(found)) {
        found_works.insert(match.entry->slug, match.score);
    }
    for (const auto& franchise : std::as_const(franchises_)) {
        int best = 0;
        int named = 0;
        for (const auto& slug : franchise.works) {
            if (const int work = found_works.value(slug); work > 0) {
                best = std::max(best, std::min(work, kExact - 1));
                ++named;
            }
        }
        const int own = score(asked, franchise.name);
        if (own > 0 || named > 1) {
            found.append({.score = std::max(own, best), .franchise = &franchise});
        }
    }
    std::ranges::sort(found, [](const Found& a, const Found& b) {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        if (!a.entry || !b.entry) {
            return !a.entry &&
                   (b.entry || compareTitles(a.franchise->title, b.franchise->title) < 0);
        }
        if (a.entry->archived != b.entry->archived) {
            return b.entry->archived;
        }
        if (a.entry->lastActivityAt != b.entry->lastActivityAt) {
            return a.entry->lastActivityAt > b.entry->lastActivityAt;
        }
        return compareTitles(a.entry->title, b.entry->title) < 0;
    });
    QList<Row> rows;
    for (const auto& match : found) {
        if (rows.size() == kLibraryRows) {
            break;
        }
        const auto section = match.score == kExact ? Section::Best : Section::Library;
        if (match.franchise) {
            rows.append({.section = section,
                         .id = QString::number(match.franchise->id),
                         .title = match.franchise->title,
                         .detail = QStringLiteral("Franquicia · %1 animes")
                                       .arg(display::count(match.franchise->works.size())),
                         .posterUrl = match.franchise->posterUrl,
                         .kind = Kind::Franchise,
                         .owned = true});
            continue;
        }
        auto row = rowOf(*match.entry, section);
        if (match.alternative) {
            row.detail = match.entry->alternativeTitle; // why it is here
        }
        rows.append(row);
    }
    return rows;
}

QList<SearchView::Row> SearchView::recentRows() const {
    QList<const library::LibraryEntry*> recent;
    for (const auto& entry : library_.entries()) {
        if (!entry.archived && entry.lastActivityAt.isValid()) {
            recent.append(&entry);
        }
    }
    const auto shown = std::min<qsizetype>(recent.size(), kRecentRows);
    std::ranges::partial_sort(recent, recent.begin() + shown, std::ranges::greater(),
                              &library::LibraryEntry::lastActivityAt);
    QList<Row> rows;
    for (const auto* entry : recent.first(shown)) {
        rows.append(rowOf(*entry, Section::Recent));
    }
    return rows;
}

QList<SearchView::Action> SearchView::actions() {
    // The names the app gives them; the words, others they are looked for by.
    return {
        {.id = QStringLiteral("page.library"),
         .title = QStringLiteral("Biblioteca"),
         .words = QStringLiteral("inicio mis animes")},
        {.id = QStringLiteral("page.catalog"),
         .title = QStringLiteral("Catálogo"),
         .words = QStringLiteral("explorar buscar")},
        {.id = QStringLiteral("page.schedule"),
         .title = QStringLiteral("Horario"),
         .words = QStringLiteral("calendario agenda emisión semana")},
        {.id = QStringLiteral("page.downloads"),
         .title = QStringLiteral("Descargas"),
         .words = QStringLiteral("cola más tarde después")},
        {.id = QStringLiteral("page.storage"),
         .title = QStringLiteral("Almacenamiento"),
         .words = QStringLiteral("disco espacio limpiar papelera vistos")},
        {.id = QStringLiteral("page.history"),
         .title = QStringLiteral("Historial"),
         .words = QStringLiteral("lo que he visto vistos recientes")},
        {.id = QStringLiteral("page.statistics"),
         .title = QStringLiteral("Estadísticas"),
         .words = QStringLiteral("esta semana este mes este año tiempo horas géneros racha")},
        {.id = QStringLiteral("page.year"),
         .title = QStringLiteral("Resumen del año"),
         .words = QStringLiteral("wrapped replay anual imagen compartir")},
        {.id = QStringLiteral("filter.towatch"),
         .title = QStringLiteral("Para ver"),
         .words = QStringLiteral("en disco")},
        {.id = QStringLiteral("filter.watching"),
         .title = QStringLiteral("Viendo"),
         .words = QStringLiteral("empezados")},
        {.id = QStringLiteral("filter.airing"),
         .title = QStringLiteral("En emisión"),
         .words = QStringLiteral("emitiéndose")},
        {.id = QStringLiteral("filter.notstarted"),
         .title = QStringLiteral("Sin empezar"),
         .words = QStringLiteral("por empezar")},
        {.id = QStringLiteral("filter.watched"),
         .title = QStringLiteral("Vistos"),
         .words = QStringLiteral("terminados completados")},
        {.id = QStringLiteral("filter.favorites"),
         .title = QStringLiteral("Favoritos"),
         .words = {}},
        {.id = QStringLiteral("filter.ondisk"),
         .title = QStringLiteral("Solo en disco"),
         .words = QStringLiteral("descargados")},
        {.id = QStringLiteral("filter.watchlater"),
         .title = QStringLiteral("Ver más tarde"),
         .words = QStringLiteral("pendientes guardados")},
        {.id = QStringLiteral("filter.archive"),
         .title = QStringLiteral("Archivo"),
         .words = QStringLiteral("archivados")},
        {.id = kToggleQueue,
         .title = {}, // what it does now
         .words = QStringLiteral("cola descargas pausar reanudar iniciar detener continuar")},
        {.id = QStringLiteral("downloads.folder"),
         .title = QStringLiteral("Abrir la carpeta de descargas"),
         .words = QStringLiteral("archivos vídeos")},
        {.id = QStringLiteral("settings.general"),
         .title = QStringLiteral("Ajustes"),
         .words =
             QStringLiteral("general configuración opciones preferencias notificaciones avisos")},
        {.id = QStringLiteral("settings.playback"),
         .title = QStringLiteral("Ajustes de reproducción"),
         .words = QStringLiteral("reproductor vídeo mpv vlc potplayer")},
        {.id = QStringLiteral("settings.library"),
         .title = QStringLiteral("Ajustes de la biblioteca"),
         .words = QStringLiteral("franquicias spin-offs versiones alternativas")},
        {.id = QStringLiteral("settings.appearance"),
         .title = QStringLiteral("Ajustes de apariencia"),
         .words = QStringLiteral("tema oscuro claro portadas franquicias")},
        {.id = QStringLiteral("settings.downloads"),
         .title = QStringLiteral("Ajustes de descargas"),
         .words = QStringLiteral("audio doblado subtitulado servidores jdownloader límite "
                                 "añadir empezar dejar para más tarde "
                                 "episodios en descargas miniaturas compacta")},
        {.id = QStringLiteral("settings.network"),
         .title = QStringLiteral("Ajustes de red"),
         .words = QStringLiteral("proxy conexión")},
        {.id = QStringLiteral("settings.anilist"),
         .title = QStringLiteral("AniList"),
         .words = QStringLiteral("ajustes integraciones sincronizar cuenta")},
        {.id = QStringLiteral("settings.linked-devices"),
         .title = QStringLiteral("Dispositivos vinculados"),
         .words = QStringLiteral("ajustes navegador web vincular")},
        {.id = QStringLiteral("settings.about"),
         .title = QStringLiteral("Acerca de"),
         .words = QStringLiteral("ajustes versión actualizar novedades")},
    };
}

void SearchView::readGenres() {
    if (const auto now = catalog_genres_(); genres_stale_ || now != known_genres_) {
        genres_stale_ = false;
        known_genres_ = now;
        auto names = library_genres_;
        for (const auto& genre : now) {
            const auto map = genre.toMap();
            names.insert(map.value(QStringLiteral("slug")).toString(),
                         map.value(QStringLiteral("name")).toString());
        }
        genres_.clear();
        for (const auto& [slug, name] : names.asKeyValueRange()) {
            genres_.append({QStringLiteral("genre.") + slug, name, nameOf(name), {}});
        }
    }
}

qsizetype SearchView::endOf(const QList<Row>& rows, Section section) {
    const auto last = std::ranges::find_last(rows, section, &Row::section);
    return last.empty() ? rows.size() : last.begin() - rows.begin() + 1;
}

QList<SearchView::Row> SearchView::actionRows(const Name& asked) {
    const auto row = [](const Choice& choice) {
        const bool filter = choice.id.startsWith(u"filter.") || choice.id.startsWith(u"genre.");
        const bool page = choice.id.startsWith(u"page.") || choice.id.startsWith(u"settings.");
        return Row{.section = filter ? Section::Filters
                              : page ? Section::Pages
                                     : Section::Actions,
                   .id = choice.id,
                   .title = choice.title,
                   .kind = Kind::Action};
    };
    const auto queue = std::ranges::find(actions_, kToggleQueue, &Choice::id);
    if (const auto title = queue_action_(); title != queue->title) {
        queue->title = title;
        queue->name = nameOf(title);
    }
    QList<std::pair<int, Row>> found;
    if (asked.text.isEmpty()) {
        for (const auto& action : std::as_const(actions_).first(kActionRows)) {
            found.append({0, row(action)});
        }
    }
    // A letter or two are the start of half the genres.
    const bool whole = asked.compact.size() >= 3;
    const auto look = [&](const QList<Choice>& choices) {
        for (const auto& choice : choices) {
            const int written = score(asked, choice.name);
            const int title = written > 0 ? written : looseScore(asked, choice.name);
            const int words = whole ? score(asked, choice.words) : 0;
            const int best = std::max(title, words / 2);
            if (best > 0 && (choice.id != u"settings.anilist" || anilist_())) {
                found.append({best, row(choice)});
            }
        }
    };
    look(actions_);
    if (whole) {
        readGenres();
        look(genres_);
    }
    std::ranges::stable_sort(found, std::ranges::greater(), &std::pair<int, Row>::first);
    // By kind, that of the best first.
    QList<Row> rows;
    for (const auto& [score, action] :
         found.first(std::min<qsizetype>(found.size(), kActionRows))) {
        rows.insert(endOf(rows, action.section), action);
    }
    return rows;
}

void SearchView::open() {
    query_.clear();
    emit queryChanged();
    debounce_.stop();
    request_.reset();
    shown_works_.clear();
    known_.clear();
    touched_ = false;
    pointed_ = -1;
    readTitles(); // now, not on the first letter
    searching_ = false;
    problem_.clear();
    startWith(recentRows() + actionRows({}));
    emit stateChanged();
}

void SearchView::setQuery(const QString& query) {
    if (query == query_) {
        return;
    }
    const auto before = query_.simplified();
    query_ = query;
    emit queryChanged();
    const auto text = query.simplified();
    if (text == before) {
        return; // a space while typing asks for the same
    }
    touched_ = false;
    pointed_ = -1;
    debounce_.stop();
    request_.reset();
    searching_ = false;
    const auto known = answers_.constFind(text.toCaseFolded());
    if (text.isEmpty()) {
        problem_.clear();
        shown_works_.clear();
        startWith(recentRows() + actionRows({}));
    } else if (text.size() < kAskFrom) {
        problem_.clear();
        startWith(compose({}));
    } else if (known != answers_.cend() &&
               known->at.msecsTo(QDateTime::currentDateTimeUtc()) < kAnswerLifeMs) {
        problem_.clear();
        startWith(compose(known->works));
    } else {
        // Until its own answer, those of the text before it that also have this name.
        const auto asked = nameOf(text);
        auto still = shown_works_;
        still.removeIf([&asked](const api::AnimeSummary& anime) {
            const auto name = nameOf(anime.title);
            return score(asked, name) == 0 && looseScore(asked, name) == 0;
        });
        searching_ = true;
        startWith(compose(still));
        const auto pause =
            paused_until_.isValid() ? QDateTime::currentDateTimeUtc().msecsTo(paused_until_) : 0;
        debounce_.start(std::max(kTypingPause, std::chrono::milliseconds(pause)));
    }
    emit stateChanged();
}

void SearchView::retry() {
    if (problem_.isEmpty() || searching_) {
        return;
    }
    searching_ = true;
    emit stateChanged();
    askCatalog();
}

void SearchView::nameQueue() {
    const auto row = std::ranges::find(rows_, kToggleQueue, &Row::id);
    if (row == rows_.end()) {
        return;
    }
    if (const auto title = queue_action_(); title != row->title) {
        row->title = title;
        const auto changed = index(static_cast<int>(row - rows_.begin()));
        emit dataChanged(changed, changed, {TitleRole, Qt::DisplayRole});
    }
}

void SearchView::askCatalog() {
    const auto asked = query_.simplified();
    // The request lives as long as its context: a new text drops both.
    request_ = std::make_unique<QObject>();
    api_.suggestions(asked, request_.get(),
                     [this, asked](const api::Result<QList<api::AnimeSummary>>& result) {
                         receive(asked, result);
                     });
}

void SearchView::receive(const QString& asked,
                         const api::Result<QList<api::AnimeSummary>>& result) {
    request_.release()->deleteLater(); // it is answering through it
    if (!result) {
        using Kind = api::ApiError::Kind;
        const auto& error = result.error();
        if (error.kind == Kind::RateLimited) {
            const auto wait = std::max(error.retryAfter, std::chrono::seconds(1));
            paused_until_ = QDateTime::currentDateTimeUtc().addSecs(wait.count());
            debounce_.start(wait);
            return;
        }
        searching_ = false;
        problem_ = error.kind == Kind::Offline || error.kind == Kind::Timeout
                       ? QStringLiteral("Sin conexión: solo se busca en tu biblioteca.")
                       : QStringLiteral("El catálogo no responde: solo se busca en tu biblioteca.");
        merge(shown_works_);
        emit stateChanged();
        return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    if (answers_.size() >= kAnswersKept) {
        auto oldest = answers_.cbegin();
        for (auto it = answers_.cbegin(); it != answers_.cend(); ++it) {
            if (it->at < oldest->at) {
                oldest = it;
            }
        }
        answers_.erase(oldest);
    }
    answers_.insert(asked.toCaseFolded(), {.works = result->value, .at = now});
    searching_ = false;
    problem_.clear();
    merge(result->value);
    emit stateChanged();
}

QList<SearchView::Row> SearchView::compose(const QList<api::AnimeSummary>& works) {
    const auto asked = nameOf(query_);
    shown_works_ = works;
    auto library = libraryRows(asked);
    QList<Row> catalog;
    for (const auto& anime : works) {
        known_.insert(anime.slug, anime);
        if (catalog.size() == kCatalogRows || library_.contains(anime.slug) ||
            std::ranges::contains(catalog, anime.slug, &Row::id)) {
            continue; // in the library it goes there, by its name
        }
        auto row = rowOf(anime);
        if (nameOf(anime.title).compact == asked.compact) {
            row.section = Section::Best;
        }
        catalog.append(row);
    }
    // The one called just so first, wherever it is.
    const auto best = [](const Row& row) { return row.section == Section::Best; };
    auto rows = library + catalog;
    std::ranges::stable_partition(rows, best);
    if (!asked.text.isEmpty()) { // only signs are the name of nothing
        rows += actionRows(asked);
    }
    const bool nothing = !searching_ && works.isEmpty();
    if (query_.simplified().size() >= kAskFrom && problem_.isEmpty() && !nothing) {
        rows.insert(endOf(rows, Section::Actions),
                    {.section = Section::Actions,
                     .id = kSearchCatalog,
                     .title = QStringLiteral("Buscar «%1» en el catálogo").arg(query_.simplified()),
                     .kind = Kind::Action});
    }
    return rows;
}

void SearchView::merge(const QList<api::AnimeSummary>& works) {
    auto rows = compose(works);
    const auto pointed = std::min<int>(pointed_, static_cast<int>(rows_.size()) - 1);
    // On nothing, or on "search the catalog", which this answers: the first one.
    if (rows_.isEmpty() || (!touched_ && pointed < 0 && rows_[current_].id == kSearchCatalog)) {
        setRows(rows, 0);
        return;
    }
    const auto now = std::ranges::find(rows, rows_[current_].key(), &Row::key) - rows.begin();
    // Untouched, the first row may get above it the one called just so.
    if (!touched_ && pointed < 0 && now < rows.size() &&
        std::ranges::all_of(
            rows.first(now), [](const Row& row) { return row.section == Section::Best; })) {
        setRows(rows, static_cast<int>(now));
        return;
    }
    // Everything down to the current row and to the pointer stays as it was: first what is left of
    // the section they end in, then the sections not begun yet.
    auto fixed = rows_.first(std::max(current_, pointed) + 1);
    const auto held = fixed.last().section;
    for (auto& row : rows) {
        if (row.section == Section::Best && held != Section::Best) {
            row.section = row.owned ? Section::Library : Section::Catalog;
        }
    }
    rows.removeIf([&](const Row& row) {
        return std::ranges::contains(fixed, row.key(), &Row::key) ||
               (row.section != held && std::ranges::contains(fixed, row.section, &Row::section));
    });
    std::ranges::stable_partition(rows, [held](const Row& row) { return row.section == held; });
    setRows(fixed + rows, current_);
}

void SearchView::startWith(const QList<Row>& rows) {
    setRows(rows, 0, true);
}

void SearchView::setRows(const QList<Row>& rows, int current, bool anew) {
    emit rowsAboutToChange();
    const auto count = rows_.size();
    RowReconcile::apply(
        *this, rows_, rows, [](const Row& row) { return row.key(); },
        [](const Row& a, const Row& b) {
            QList<int> roles;
            if (a.section != b.section) {
                roles.append(SectionRole);
            }
            if (a.title != b.title) {
                roles.append({TitleRole, Qt::DisplayRole});
            }
            if (a.detail != b.detail) {
                roles.append(DetailRole);
            }
            if (a.posterUrl != b.posterUrl) {
                roles.append(PosterRole);
            }
            if (a.owned != b.owned) {
                roles.append(OwnedRole);
            }
            return roles;
        });
    if (rows_.size() != count) {
        emit countChanged();
    }
    if (const int next = rows_.isEmpty() ? -1 : current; next != current_) {
        current_ = next;
        emit currentChanged();
    }
    emit rowsChanged(anew);
}

void SearchView::setCurrent(int row) {
    if (row < 0 || row >= rows_.size()) {
        return;
    }
    touched_ = true;
    if (row != current_) {
        current_ = row;
        emit currentChanged();
    }
}

void SearchView::moveCurrent(int by) {
    if (!rows_.isEmpty()) {
        const auto count = static_cast<int>(rows_.size());
        setCurrent(((current_ + by) % count + count) % count);
    }
}

// The one period of Estadísticas that is in what was asked: «esta semana», «mes».
QString SearchView::periodIn(const Name& asked) {
    if (score(asked, nameOf(QStringLiteral("Estadísticas"))) > 0) {
        return {}; // «esta»
    }
    QString found;
    for (const auto& [words, period] :
         {std::pair{QStringLiteral("esta semana"), QStringLiteral("week")},
          std::pair{QStringLiteral("este mes"), QStringLiteral("month")},
          std::pair{QStringLiteral("este año"), QStringLiteral("year")}}) {
        if (score(asked, nameOf(words)) == 0) {
            continue;
        }
        if (!found.isEmpty()) {
            return {}; // «este»
        }
        found = period;
    }
    return found;
}

void SearchView::activate(int row) {
    if (row < 0 || row >= rows_.size()) {
        return;
    }
    const auto chosen = rows_[row];
    if (chosen.kind == Kind::Franchise) {
        emit franchiseRequested(chosen.id.toLongLong());
    } else if (chosen.kind == Kind::Action) {
        emit actionRequested(chosen.id, chosen.id == kSearchCatalog       ? query_.simplified()
                                        : chosen.id == kToggleQueue       ? chosen.title
                                        : chosen.id == u"page.statistics" ? periodIn(nameOf(query_))
                                                                          : QString());
    } else {
        emit workRequested(chosen.id, library_.contains(chosen.id));
    }
}

QString SearchView::emptyText() const {
    const auto text = query_.simplified();
    // Asked again after a failure, what was said stays until the answer.
    return text.isEmpty() || (searching_ && problem_.isEmpty()) || !rows_.isEmpty()
               ? QString()
               : QStringLiteral("No hay resultados de «%1»").arg(text);
}

library::AnimeRecord SearchView::hint(const QString& slug) const {
    const auto known = known_.constFind(slug);
    return known == known_.cend() ? library::AnimeRecord{} : library::snapshotOf(*known);
}

int SearchView::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QVariant SearchView::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= rows_.size()) {
        return {};
    }
    const auto& row = rows_[index.row()];
    switch (role) {
    case SectionRole:
        switch (row.section) {
        case Section::Best:
            return QStringLiteral("Mejor resultado");
        case Section::Recent:
            return QStringLiteral("Recientes");
        case Section::Library:
            return QStringLiteral("Biblioteca");
        case Section::Catalog:
            return QStringLiteral("Catálogo");
        case Section::Pages:
            return QStringLiteral("Páginas");
        case Section::Filters:
            return QStringLiteral("Filtros");
        case Section::Actions:
            return QStringLiteral("Acciones");
        }
        return {};
    case KindRole:
        switch (row.kind) {
        case Kind::Work:
            return QStringLiteral("work");
        case Kind::Franchise:
            return QStringLiteral("franchise");
        case Kind::Action:
            return QStringLiteral("action");
        }
        return {};
    case IdRole:
        return row.id;
    case TitleRole:
    case Qt::DisplayRole:
        return row.title;
    case DetailRole:
        return row.detail;
    case PosterRole:
        return row.posterUrl;
    case OwnedRole:
        return row.owned;
    default:
        return {};
    }
}

QHash<int, QByteArray> SearchView::roleNames() const {
    static const QHash<int, QByteArray> kRoles{
        {SectionRole, "section"}, {KindRole, "kind"},     {IdRole, "resultId"},
        {TitleRole, "title"},     {DetailRole, "detail"}, {PosterRole, "posterUrl"},
        {OwnedRole, "owned"},
    };
    return kRoles;
}

} // namespace animehub::app
