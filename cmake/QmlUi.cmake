# QmlUi.cmake - v3.18.0 UI rebuild foundation target.
# The old Widgets executable remains the shipped UI during migration.
set_source_files_properties(src/ui_qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_executable(SlimeFinderQml WIN32
    src/ui_qml/main.cpp
    src/ui_qml/QmlUiBridge.cpp
    src/ui_qml/QmlUiBridge.h
    src/ui_qml/MapView.cpp
    src/ui_qml/MapView.h
    src/platform/windows/app.rc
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
        src/ui_qml/components/AppComboBox.qml
        src/ui_qml/components/AppIcon.qml
        src/ui_qml/components/ActivityDock.qml
        src/ui_qml/components/CacheDownloadOverlay.qml
        src/ui_qml/components/InfoOverlay.qml
        src/ui_qml/components/AboutOverlay.qml
        src/ui_qml/components/AdvancedOverlay.qml
        src/ui_qml/components/GpuOverlay.qml
        src/ui_qml/components/PatternEditorOverlay.qml
        src/ui_qml/components/ChatToast.qml
        src/ui_qml/components/UpdateOverlay.qml
        src/ui_qml/components/AppSwitch.qml
        src/ui_qml/components/HardwareActivityPanel.qml
        src/ui_qml/components/SettingsRow.qml
        src/ui_qml/components/Field.qml
        src/ui_qml/components/SegmentedControl.qml
        src/ui_qml/pages/SearchPage.qml
        src/ui_qml/pages/CachePage.qml
        src/ui_qml/pages/SettingsPage.qml
)


if(WIN32)
    set_source_files_properties(src/platform/windows/app.rc PROPERTIES COMPILE_FLAGS
        "/I\"${CMAKE_CURRENT_SOURCE_DIR}/assets\"")
endif()

# The QML executable links the same legacy GUI sources during the migration;
# the hidden Widgets MainWindow remains the controller/model owner until each
# surface is extracted into dedicated view models.
target_sources(SlimeFinderQml PRIVATE
    src/gui/dialogs/AfkDialog.cpp
    src/gui/services/BedrockRiverFilter.cpp
    src/gui/widgets/MapPreviewWidget.cpp
    src/gui/widgets/CacheCoverageMap.cpp
    src/gui/dialogs/CacheDownloadDialog.cpp
    src/gui/dialogs/CacheZipImportDialog.cpp
    src/gui/dialogs/MapDialog.cpp
    src/gui/mainwindow/MainWindow.cpp
    src/gui/widgets/PatternEditor.cpp
    src/gui/widgets/PatternEditorPanel.cpp
    src/gui/dialogs/UpdateDialog.cpp
    src/gui/services/TelemetryClient.cpp
    src/gui/services/CacheDownloadClient.cpp
    src/cache/CacheZipImporter.cpp
    src/i18n/UiText.cpp
    src/i18n/UiStrings.cpp
    src/gui/dialogs/HelpDialog.cpp
    src/gui/dialogs/SettingsDialog.cpp
    src/gui/panels/FeedbackPanel.cpp
    src/gui/panels/LogPanel.cpp
    src/gui/panels/CommandTerminal.cpp
    src/gui/panels/ProgressStreamPanel.cpp
    src/gui/pages/PrescanCachePanel.cpp
    src/gui/mainwindow/MainWindowWidgets.h
    src/utils/Logger.cpp
    src/utils/LogBus.cpp
    src/utils/CrashDump.cpp
    src/utils/ThemeManager.cpp
    src/utils/SoundPlayer.cpp
    src/platform/windows/SystemMetrics.cpp
)

file(GLOB SLIME_UI_ICON_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml/assets/icons/*.svg ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml/assets/icons/*.png)
file(GLOB SLIME_UI_ICON_WHITE_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml/assets/icons-white/*.svg)
file(GLOB SLIME_UI_ICON_MUTED_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml/assets/icons-muted/*.svg)
qt_add_resources(SlimeFinderQml "qml_icons"
    PREFIX "/icons"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml/assets/icons
    FILES ${SLIME_UI_ICON_FILES})
qt_add_resources(SlimeFinderQml "qml_icons_white"
    PREFIX "/icons-white"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml/assets/icons-white
    FILES ${SLIME_UI_ICON_WHITE_FILES})
qt_add_resources(SlimeFinderQml "qml_icons_muted"
    PREFIX "/icons-muted"
    BASE ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml/assets/icons-muted
    FILES ${SLIME_UI_ICON_MUTED_FILES})

target_include_directories(SlimeFinderQml PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(SlimeFinderQml PRIVATE
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::QuickLayouts
    Qt6::Svg
    Qt6::QuickDialogs2
    Qt6::Widgets
    Qt6::Network
    slime_core
    slime_gpu
    miniz
    OpenMP::OpenMP_CXX
)


if(WIN32)
    target_link_libraries(SlimeFinderQml PRIVATE winmm dbghelp pdh)
endif()

add_custom_command(TARGET SlimeFinderQml POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/i18n
            $<TARGET_FILE_DIR:SlimeFinderQml>/assets/i18n)
add_custom_command(TARGET SlimeFinderQml POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/help
            $<TARGET_FILE_DIR:SlimeFinderQml>/assets/help)
add_custom_command(TARGET SlimeFinderQml POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/prescan
            $<TARGET_FILE_DIR:SlimeFinderQml>/assets/prescan)
add_custom_command(TARGET SlimeFinderQml POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts
            $<TARGET_FILE_DIR:SlimeFinderQml>/assets/fonts)



# Optional local deployment for a standalone QML UI build tree.
find_program(SLIME_WINDEPLOYQT windeployqt HINTS "${Qt6_DIR}/../../../bin")
if(WIN32 AND SLIME_WINDEPLOYQT)
    add_custom_target(deploy_qml_ui
        COMMAND ${SLIME_WINDEPLOYQT}
                --qmldir ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_qml
                --release --no-translations --no-compiler-runtime
                $<TARGET_FILE:SlimeFinderQml>
        COMMENT "Deploying Qt Quick runtime for SlimeFinderQml"
        VERBATIM)
endif()
