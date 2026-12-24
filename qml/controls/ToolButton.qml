import QtQuick
// By its name alone qmllint takes the template that the module brings along.
import "." as Own

// An icon button, quiet until the pointer is on it. Its text names it for screen readers and shows
// as its tooltip.
Own.Button {
    flat: !onArt
    icon.width: 18
    icon.height: 18
}
