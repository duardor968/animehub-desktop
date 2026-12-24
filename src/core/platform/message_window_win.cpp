#include "message_window.h"

#include <QThreadPool>

#include <windows.h>

namespace animehub::platform {
namespace {

constexpr wchar_t kClassName[] = L"AnimeHubMessageWindow";
constexpr UINT kAnswerTimeoutMs = 1000;

HWND handle(quintptr window) {
    return reinterpret_cast<HWND>(window);
}

} // namespace

struct MessageWindow::Handler {
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<MessageWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message != WM_COPYDATA || !self) {
            return DefWindowProcW(window, message, wparam, lparam);
        }
        const auto sender = reinterpret_cast<HWND>(wparam);
        DWORD pid = 0;
        GetWindowThreadProcessId(sender, &pid);
        if (pid == 0 || static_cast<qint64>(pid) != self->pid_) {
            return FALSE;
        }
        self->other_ = reinterpret_cast<quintptr>(sender);
        const auto& data = *reinterpret_cast<const COPYDATASTRUCT*>(lparam);
        QString text;
        if (data.lpData && data.cbData >= sizeof(wchar_t)) {
            text = QString::fromWCharArray(static_cast<const wchar_t*>(data.lpData),
                                           static_cast<qsizetype>(data.cbData / sizeof(wchar_t)));
            if (const auto end = text.indexOf(QChar::Null); end >= 0) {
                text.truncate(end);
            }
        }
        // Once this returns: the other program waits for the answer.
        QMetaObject::invokeMethod(
            self,
            [self, number = static_cast<quint32>(data.dwData), text] {
                emit self->received(number, text);
            },
            Qt::QueuedConnection);
        return TRUE;
    }
};

MessageWindow::MessageWindow(QObject* parent)
    : QObject(parent), sending_(std::make_shared<std::atomic_bool>(false)) {
    const auto instance = GetModuleHandleW(nullptr);
    static const ATOM kRegistered = [instance] {
        WNDCLASSW window_class{};
        window_class.lpfnWndProc = &Handler::procedure;
        window_class.hInstance = instance;
        window_class.lpszClassName = kClassName;
        return RegisterClassW(&window_class);
    }();
    if (kRegistered == 0) {
        return;
    }
    const HWND window = CreateWindowExW(0, kClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                        instance, nullptr);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    window_ = reinterpret_cast<quintptr>(window);
}

MessageWindow::~MessageWindow() {
    if (window_) {
        SetWindowLongPtrW(handle(window_), GWLP_USERDATA, 0);
        DestroyWindow(handle(window_));
    }
}

QString MessageWindow::id() const {
    return QString::number(window_);
}

bool MessageWindow::send(quint32 number, const QStringList& texts) {
    if (!other_ || sending_->exchange(true)) {
        return false;
    }
    QThreadPool::globalInstance()->start([from = window_, to = other_, number, texts,
                                          sending = sending_] {
        for (const auto& text : texts) {
            auto words = text.toStdWString();
            COPYDATASTRUCT data{.dwData = number,
                                .cbData = static_cast<DWORD>((words.size() + 1) * sizeof(wchar_t)),
                                .lpData = words.data()};
            DWORD_PTR answer = 0;
            SendMessageTimeoutW(handle(to), WM_COPYDATA, from, reinterpret_cast<LPARAM>(&data),
                                SMTO_ABORTIFHUNG, kAnswerTimeoutMs, &answer);
        }
        sending->store(false);
    });
    return true;
}

void MessageWindow::closeOther() const {
    if (other_) {
        PostMessageW(handle(other_), WM_CLOSE, 0, 0);
    }
}

} // namespace animehub::platform
