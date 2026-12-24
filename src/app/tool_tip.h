#pragma once

class QQmlEngine;

namespace animehub::app {

// Every `ToolTip.text` of a window shows in one shared tooltip, which Qt builds from the
// application's style, FluentWinUI3 while some page wears it. This gives them AnimeHub's instead,
// so there is one tooltip on every page. Before the first page loads; goes with FluentWinUI3.
bool shareToolTip(QQmlEngine& engine);

} // namespace animehub::app
