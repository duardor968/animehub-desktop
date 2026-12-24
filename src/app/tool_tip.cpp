#include "tool_tip.h"

#include <QQmlComponent>
#include <QQmlEngine>
#include <QVariant>

namespace animehub::app {

bool shareToolTip(QQmlEngine& engine) {
    QQmlComponent component(&engine, "AnimeHub.Controls", "ToolTip");
    auto* tip = component.create();
    if (!tip) {
        qWarning("%s", qPrintable(component.errorString()));
        return false;
    }
    tip->setParent(&engine);
    // Where QQuickToolTipAttached looks for it before making its own (Qt 6.12).
    engine.setProperty("_q_shared_QQuickToolTip", QVariant::fromValue(tip));
    return true;
}

} // namespace animehub::app
