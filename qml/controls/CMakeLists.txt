# AnimeHub's own control style, on Qt's templates (QtQuick.Templates), which it brings along:
# `import AnimeHub.Controls` instead of QtQuick.Controls. It is also the application's style
# (QQuickStyle::setStyle), for what Qt itself draws, as the tooltips.
qt_add_library(animehub-controls STATIC)
set_source_files_properties(Tokens.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(animehub-controls
  URI AnimeHub.Controls
  VERSION 1.0
  OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/AnimeHub/Controls"
  DEPENDENCIES QtQuick
  IMPORTS QtQuick.Templates
  QML_FILES
    Tokens.qml
    FocusRing.qml
    Icon.qml
    Surface.qml
    ButtonLabel.qml
    Face.qml
    LineFace.qml
    BarLine.qml
    EditMenu.qml
    AbstractButton.qml
    ApplicationWindow.qml
    Bar.qml
    BusyIndicator.qml
    Button.qml
    CheckBox.qml
    ComboBox.qml
    Control.qml
    Dialog.qml
    DialogButtonBox.qml
    ItemDelegate.qml
    Label.qml
    Menu.qml
    MenuItem.qml
    MenuSeparator.qml
    Popup.qml
    ProgressBar.qml
    RadioButton.qml
    ScrollBar.qml
    ScrollView.qml
    SearchField.qml
    SegmentButton.qml
    SegmentedControl.qml
    SpinBox.qml
    SplitView.qml
    Switch.qml
    TabBar.qml
    TabButton.qml
    TextField.qml
    ToolButton.qml
    ToolTip.qml
    Veil.qml
    WheelScroll.qml
)
target_link_libraries(animehub-controls PRIVATE Qt6::Quick Qt6::QuickControls2)
