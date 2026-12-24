# AnimeHub's own control style, on Qt's templates (QtQuick.Templates): `import AnimeHub.Controls`
# instead of QtQuick.Controls. It is a Qt Quick Controls style in its own right, so once no page
# uses FluentWinUI3 it can also be the application's (QQuickStyle::setStyle).
qt_add_library(animehub-controls STATIC)
set_source_files_properties(Tokens.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(animehub-controls
  URI AnimeHub.Controls
  VERSION 1.0
  OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/AnimeHub/Controls"
  DEPENDENCIES QtQuick QtQuick.Templates
  QML_FILES
    Tokens.qml
    FocusRing.qml
    Icon.qml
    Surface.qml
    ButtonLabel.qml
    EditMenu.qml
    BusyIndicator.qml
    Button.qml
    CheckBox.qml
    ComboBox.qml
    Dialog.qml
    DialogButtonBox.qml
    ItemDelegate.qml
    Label.qml
    Menu.qml
    MenuItem.qml
    MenuSeparator.qml
    ProgressBar.qml
    ScrollBar.qml
    ScrollView.qml
    SegmentButton.qml
    SegmentedControl.qml
    SpinBox.qml
    Switch.qml
    TabBar.qml
    TabButton.qml
    TextField.qml
    ToolButton.qml
    ToolTip.qml
)
target_link_libraries(animehub-controls PRIVATE Qt6::Quick Qt6::QuickControls2)
