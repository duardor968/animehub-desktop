#include "api_client.h"

#include "api_json.h"

#include <QHttpHeaders>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimeZone>
#include <QUrlQuery>

namespace animehub::api {
namespace {

constexpr qint64 kMaxBodyBytes = 16 * 1024 * 1024;
constexpr int kSearchLimit = 100;
constexpr int kMaxCatalogPage = 500;

QString statusQueryValue(AnimeStatus status) {
    switch (status) {
    case AnimeStatus::Airing:
        return QStringLiteral("emision");
    case AnimeStatus::Finished:
        return QStringLiteral("finalizado");
    case AnimeStatus::Upcoming:
    case AnimeStatus::Paused: // the API's "proximamente" returns both
        return QStringLiteral("proximamente");
    case AnimeStatus::Unknown:
        break;
    }
    return {};
}

QString orderQueryValue(CatalogOrder order) {
    switch (order) {
    case CatalogOrder::Score:
        return QStringLiteral("score");
    case CatalogOrder::Popular:
        return QStringLiteral("popular");
    case CatalogOrder::Title:
        return QStringLiteral("title");
    case CatalogOrder::LatestAdded:
        return QStringLiteral("latest_added");
    case CatalogOrder::LatestReleased:
        return QStringLiteral("latest_released");
    case CatalogOrder::Default:
        break;
    }
    return {};
}

// An offset's `+` would reach the server as a space.
QString timeQueryValue(const QString& text) {
    return QString::fromLatin1(QUrl::toPercentEncoding(text, ":"));
}

// Some seconds, or a moment: how far it is, by the clock of the server that says it.
std::chrono::seconds retryAfter(const QNetworkReply& reply) {
    using Header = QHttpHeaders::WellKnownHeader;
    const auto headers = reply.headers();
    auto seconds = headers.intValue(Header::RetryAfter);
    if (const auto moment = headers.dateTimeValue(Header::RetryAfter); !seconds && moment) {
        seconds = headers.dateTimeValue(Header::Date)
                      .value_or(QDateTime::currentDateTimeUtc())
                      .secsTo(*moment);
    }
    return seconds && *seconds > 0 ? std::chrono::seconds(std::min<qint64>(*seconds, 3600))
                                   : std::chrono::seconds(30);
}

// The time the server gave to its answer; none if it is not one of this century since AnimeHub
// exists: its clock is not set, or somebody else wrote it.
QDateTime dateOf(const QNetworkReply& reply) {
    static const QDateTime kFirst(QDate(2026, 1, 1), QTime(0, 0), QTimeZone::UTC);
    static const QDateTime kLast(QDate(2100, 1, 1), QTime(0, 0), QTimeZone::UTC);
    const auto headers = reply.headers();
    // An answer with no header at all cannot be asked for the value of one.
    const auto date = headers.isEmpty()
                          ? std::nullopt
                          : headers.dateTimeValue(QHttpHeaders::WellKnownHeader::Date);
    return date && *date >= kFirst && *date < kLast ? *date : QDateTime();
}

ApiError errorFrom(QNetworkReply& reply, const QByteArray& body) {
    const int status = reply.attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    ApiError error;
    error.httpStatus = status;
    if (status == 0) {
        error.kind = reply.error() == QNetworkReply::OperationCanceledError ||
                             reply.error() == QNetworkReply::TimeoutError
                         ? ApiError::Kind::Timeout
                         : ApiError::Kind::Offline;
        error.message = reply.errorString();
        return error;
    }
    error.kind = status == 404   ? ApiError::Kind::NotFound
                 : status == 429 ? ApiError::Kind::RateLimited
                                 : ApiError::Kind::Server;
    if (error.kind == ApiError::Kind::RateLimited) {
        error.retryAfter = retryAfter(reply);
    }
    const auto problem = json::decodeProblem(body);
    error.byApi = problem.has_value();
    error.message = problem ? (problem->detail.isEmpty() ? problem->title : problem->detail)
                            : QStringLiteral("HTTP %1").arg(status);
    return error;
}

} // namespace

ApiClient::ApiClient(QNetworkAccessManager& network, Options options, QObject* parent)
    : QObject(parent), network_(network), options_(std::move(options)),
      cache_(options_.cacheDirectory) {
    if (!options_.baseUrl.path().endsWith(QLatin1Char('/'))) {
        options_.baseUrl.setPath(options_.baseUrl.path() + QLatin1Char('/'));
    }
}

QUrl ApiClient::endpoint(const QString& relative) const {
    return options_.baseUrl.resolved(QUrl(relative));
}

QUrl ApiClient::catalogUrl(const QUrl& base, const CatalogQuery& query) {
    QUrl url = base.resolved(QUrl(QStringLiteral("catalog")));
    QUrlQuery params;
    const auto search = query.search.simplified().left(kSearchLimit);
    if (!search.isEmpty()) {
        params.addQueryItem(QStringLiteral("search"), search);
    }
    for (const auto& category : query.categories) {
        params.addQueryItem(QStringLiteral("category"), category);
    }
    for (const auto& genre : query.genres) {
        params.addQueryItem(QStringLiteral("genre"), genre);
    }
    if (query.status) {
        if (const auto value = statusQueryValue(*query.status); !value.isEmpty()) {
            params.addQueryItem(QStringLiteral("status"), value);
        }
    }
    if (query.minYear) {
        params.addQueryItem(QStringLiteral("minYear"), QString::number(*query.minYear));
    }
    if (query.maxYear) {
        params.addQueryItem(QStringLiteral("maxYear"), QString::number(*query.maxYear));
    }
    if (query.letter.size() == 1) {
        params.addQueryItem(QStringLiteral("letter"), query.letter);
    }
    if (const auto order = orderQueryValue(query.order); !order.isEmpty()) {
        params.addQueryItem(QStringLiteral("order"), order);
    }
    params.addQueryItem(QStringLiteral("page"),
                        QString::number(std::clamp(query.page, 1, kMaxCatalogPage)));
    url.setQuery(params);
    return url;
}

template <class T, class Decoder>
ApiClient::RawCallback ApiClient::decodeWith(Decoder decoder, Callback<T> done) const {
    return [decoder = std::move(decoder), done = std::move(done)](
               const Result<QByteArray>& raw,
               const std::function<void()>& accept) -> std::expected<void, QString> {
        if (!raw) {
            done(std::unexpected(raw.error()));
            return {};
        }
        auto decoded = decoder(raw->value);
        if (!decoded) {
            return std::unexpected(decoded.error());
        }
        accept();
        done(Fetched<T>{.value = std::move(*decoded),
                        .origin = raw->origin,
                        .savedAt = raw->savedAt,
                        .offline = raw->offline});
        return {};
    };
}

void ApiClient::home(QObject* context, Callback<Home> done, CachePolicy policy) {
    get(endpoint(QStringLiteral("home")), policy, context,
        decodeWith<Home>(&json::decodeHome, std::move(done)));
}

void ApiClient::catalog(const CatalogQuery& query, QObject* context, Callback<CatalogPage> done,
                        CachePolicy policy) {
    get(catalogUrl(options_.baseUrl, query), policy, context,
        decodeWith<CatalogPage>(&json::decodeCatalog, std::move(done)));
}

void ApiClient::suggestions(const QString& text, QObject* context,
                            Callback<QList<AnimeSummary>> done) {
    const auto query = text.simplified().left(kSearchLimit);
    if (query.size() < 2) {
        done(Fetched<QList<AnimeSummary>>{});
        return;
    }
    QUrl url = endpoint(QStringLiteral("catalog/suggestions"));
    url.setQuery(QUrlQuery{{QStringLiteral("q"), query}});
    get(url, CachePolicy::NetworkOnly, context,
        decodeWith<QList<AnimeSummary>>(&json::decodeSuggestions, std::move(done)));
}

void ApiClient::anime(const QString& slug, QObject* context, Callback<AnimeDetail> done,
                      CachePolicy policy, const QString& as_of) {
    if (!json::isSafeSlug(slug)) {
        done(std::unexpected(
            ApiError{.kind = ApiError::Kind::NotFound, .message = QStringLiteral("bad slug")}));
        return;
    }
    get(endpoint(QStringLiteral("anime/") + slug), policy, context,
        decodeWith<AnimeDetail>(&json::decodeAnime, std::move(done)), as_of);
}

void ApiClient::episodes(const QString& slug, int page, QObject* context,
                         Callback<EpisodePage> done, CachePolicy policy, const QString& as_of) {
    if (!json::isSafeSlug(slug)) {
        done(std::unexpected(
            ApiError{.kind = ApiError::Kind::NotFound, .message = QStringLiteral("bad slug")}));
        return;
    }
    QUrl url = endpoint(QStringLiteral("anime/") + slug + QStringLiteral("/episodes"));
    url.setQuery(QUrlQuery{{QStringLiteral("page"), QString::number(std::max(page, 1))}});
    get(url, policy, context, decodeWith<EpisodePage>(&json::decodeEpisodes, std::move(done)),
        as_of);
}

void ApiClient::changes(const QString& since, QObject* context, Callback<AnimeChanges> done) {
    QUrl url = endpoint(QStringLiteral("anime/changes"));
    url.setQuery(QUrlQuery{{QStringLiteral("since"), timeQueryValue(since)}});
    get(url, CachePolicy::NetworkOnly, context,
        decodeWith<AnimeChanges>(&json::decodeChanges, std::move(done)));
}

void ApiClient::schedule(QObject* context, Callback<Schedule> done, CachePolicy policy) {
    get(endpoint(QStringLiteral("schedule")), policy, context,
        decodeWith<Schedule>(&json::decodeSchedule, std::move(done)));
}

void ApiClient::resolve(const QString& slug, const ResolveRequest& request, QObject* context,
                        Callback<Resolution> done) {
    if (!json::isSafeSlug(slug)) {
        done(std::unexpected(
            ApiError{.kind = ApiError::Kind::NotFound, .message = QStringLiteral("bad slug")}));
        return;
    }
    post(endpoint(QStringLiteral("anime/") + slug + QStringLiteral("/downloads/resolve")),
         json::encodeResolveRequest(request), context,
         decodeWith<Resolution>(&json::decodeResolution, std::move(done)));
}

bool ApiClient::giveCopy(const QUrl& url, const RawCallback& done, bool offline) const {
    auto entry = cache_.read(url);
    if (!entry) {
        return false;
    }
    if (done(Fetched<QByteArray>{.value = std::move(entry->body),
                                 .origin = Origin::Cache,
                                 .savedAt = entry->savedAt,
                                 .offline = offline},
             [] {})) {
        return true;
    }
    cache_.remove(url);
    return false;
}

void ApiClient::get(const QUrl& url, CachePolicy policy, QObject* context, RawCallback done,
                    const QString& as_of) {
    if (policy == CachePolicy::CacheThenNetwork) {
        giveCopy(url, done, false);
    }
    QUrl asked = url;
    if (!as_of.isEmpty()) {
        QUrlQuery query(url);
        query.addQueryItem(QStringLiteral("asOf"), timeQueryValue(as_of));
        asked.setQuery(query);
    }
    QNetworkRequest request(asked);
    request.setHeader(QNetworkRequest::UserAgentHeader, options_.userAgent);
    request.setRawHeader("Accept", "application/json");
    request.setTransferTimeout(options_.timeout);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute,
                         QNetworkRequest::AlwaysNetwork);
    send(network_.get(request), url, policy, context, std::move(done));
}

void ApiClient::post(const QUrl& url, const QByteArray& body, QObject* context, RawCallback done) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, options_.userAgent);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    request.setRawHeader("Accept", "application/json");
    request.setTransferTimeout(options_.timeout);
    send(network_.post(request, body), url, CachePolicy::NetworkOnly, context, std::move(done));
}

void ApiClient::send(QNetworkReply* reply, const QUrl& url, CachePolicy policy, QObject* context,
                     RawCallback done) {
    // A reply whose context died still has to be released.
    connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
    // Nobody waits for it any more: it stops taking the connection.
    connect(context, &QObject::destroyed, reply, [reply](QObject* gone) {
        disconnect(reply, nullptr, gone, nullptr);
        reply->abort();
    });
    connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received, qint64) {
        if (received > kMaxBodyBytes) {
            reply->abort();
        }
    });
    connect(
        reply, &QNetworkReply::finished, context,
        [this, reply, url, policy, done = std::move(done)] {
            const auto body = reply->isOpen() ? reply->readAll() : QByteArray();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto tell_time = [this, reply] {
                if (const auto date = dateOf(*reply); date.isValid()) {
                    emit answered(date);
                }
            };
            ApiError error;
            if (reply->error() == QNetworkReply::NoError && status >= 200 && status < 300) {
                const auto given =
                    done(Fetched<QByteArray>{.value = body, .origin = Origin::Network}, [&] {
                        tell_time();
                        if (policy != CachePolicy::NetworkOnly) {
                            cache_.write(url, body);
                        }
                    });
                if (given) {
                    return;
                }
                error = {.kind = ApiError::Kind::Contract, .message = given.error()};
            } else {
                error = errorFrom(*reply, body);
                if (error.byApi) {
                    tell_time();
                }
            }
            // What the API says it does not have, a copy would deny.
            if (policy == CachePolicy::NetworkElseCache && error.kind != ApiError::Kind::NotFound &&
                giveCopy(url, done, error.offline())) {
                return;
            }
            done(std::unexpected(std::move(error)), {});
        });
}

} // namespace animehub::api
