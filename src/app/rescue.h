#ifndef ANIMEHUB_APP_RESCUE_H
#define ANIMEHUB_APP_RESCUE_H

#include <QString>

namespace animehub::app {

// Says why AnimeHub cannot open and, when it is because the library in `data` is damaged, offers
// what there is to replace it with: the best there is, or another the person chooses. Whether one
// now waits to be restored, for which AnimeHub starts again.
bool offerRescue(const QString& data, const QString& problem);

} // namespace animehub::app

#endif // ANIMEHUB_APP_RESCUE_H
