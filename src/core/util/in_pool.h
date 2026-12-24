#ifndef ANIMEHUB_CORE_UTIL_IN_POOL_H
#define ANIMEHUB_CORE_UTIL_IN_POOL_H

#include <QFuture>
#include <QObject>
#include <QPromise>
#include <QThreadPool>

#include <memory>
#include <utility>

namespace animehub::util {

// Runs `work` in the pool and gives what it returns to `then` on `receiver`'s thread, unless
// `receiver` is gone by then. `work` may end after it: it owns what it uses.
template <typename Work, typename Then> void inPool(QObject* receiver, Work work, Then then) {
    using Result = decltype(work());
    auto promise = std::make_shared<QPromise<Result>>();
    promise->start();
    promise->future().then(receiver,
                           [then = std::move(then)](const Result& result) { then(result); });
    QThreadPool::globalInstance()->start([promise, work = std::move(work)] {
        promise->addResult(work());
        promise->finish();
    });
}

} // namespace animehub::util

#endif // ANIMEHUB_CORE_UTIL_IN_POOL_H
