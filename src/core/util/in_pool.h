#ifndef ANIMEHUB_CORE_UTIL_IN_POOL_H
#define ANIMEHUB_CORE_UTIL_IN_POOL_H

#include <QFuture>
#include <QObject>
#include <QPromise>
#include <QThreadPool>

#include <memory>
#include <utility>

namespace animehub::util {

// Where a disk is read, or a system asked, that may never answer: the application waits for the
// global pool when it closes, and for nobody here. It is never deleted, for that would wait too.
inline QThreadPool& pool() {
    static auto* const pool = [] {
        auto* const made = new QThreadPool;
        made->setMaxThreadCount(64); // they wait: a disk that hangs leaves room for the others
        return made;
    }();
    return *pool;
}

// Runs `work` in that pool and gives what it returns to `then` on `receiver`'s thread, unless
// `receiver` is gone by then. `work` may end after it: it owns what it uses.
template <typename Work, typename Then>
void inPool(QObject* receiver, Work work, Then then, QThreadPool& in = pool()) {
    using Result = decltype(work());
    auto promise = std::make_shared<QPromise<Result>>();
    promise->start();
    promise->future().then(receiver,
                           [then = std::move(then)](const Result& result) { then(result); });
    in.start([promise, work = std::move(work)] {
        promise->addResult(work());
        promise->finish();
    });
}

} // namespace animehub::util

#endif // ANIMEHUB_CORE_UTIL_IN_POOL_H
