# QmlUi.cmake - v3.18.0 UI rebuild foundation target.
# The old Widgets executable remains the shipped UI during migration.
set_source_files_properties(src/ui_qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_executable(SlimeFinderQml WIN32
    src/ui_qml/main.cpp
)

qt_add_qml_module(SlimeFinderQml
    URI SlimeFinder
    VERSION 1.0
    # The repository path contains non-ASCII characters; Qt's configure-time
    # qmlimportscanner invocation mangles that path. Runtime imports still work
    # from the Qt installation, and packaging uses windeployqt later.
    NO_IMPORT_SCAN
    QML_FILES
        src/ui_qml/Main.qml
        src/ui_qml/Theme.qml
        src/ui_qml/components/AppButton.qml
        src/ui_qml/components/AppCard.qml
        src/ui_qml/components/Field.qml
        src/ui_qml/components/SegmentedControl.qml
        src/ui_qml/pages/SearchPage.qml
        src/ui_qml/pages/CachePage.qml
        src/ui_qml/pages/SettingsPage.qml
)

target_include_directories(SlimeFinderQml PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(SlimeFinderQml PRIVATE
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::QuickLayouts
    Qt6::Svg
)

