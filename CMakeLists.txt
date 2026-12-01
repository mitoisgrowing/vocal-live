cmake_minimum_required(VERSION 3.22)
project(VOCAL_LIVE VERSION 0.1.0)

# FORCE: JUCE declares this as an option() that would otherwise stay OFF in the cache.
set(JUCE_WEBVIEW2_PACKAGE_LOCATION "${CMAKE_CURRENT_SOURCE_DIR}/third_party/webview2pkg" CACHE PATH "" FORCE)
add_subdirectory(third_party/JUCE JUCE)

# Test bench only: JUCE's stock host with ASIO (not built by default).
add_subdirectory(third_party/JUCE/extras/AudioPluginHost AudioPluginHost EXCLUDE_FROM_ALL)
target_compile_definitions(AudioPluginHost PRIVATE JUCE_ASIO=1)
target_include_directories(AudioPluginHost PRIVATE third_party/asiosdk/common)

juce_add_gui_app(VocalLive
    PRODUCT_NAME "VOCAL LIVE"
    COMPANY_NAME "mito"
    MICROPHONE_PERMISSION_ENABLED TRUE
    NEEDS_WEBVIEW2 TRUE
    ICON_BIG "${CMAKE_CURRENT_SOURCE_DIR}/ui/logo.svg"
    ICON_SMALL "${CMAKE_CURRENT_SOURCE_DIR}/ui/logo.svg")
juce_generate_juce_header(VocalLive)

target_sources(VocalLive PRIVATE Source/Main.cpp Source/WinCapture.cpp)
target_include_directories(VocalLive PRIVATE third_party/asiosdk/common)
target_compile_definitions(VocalLive PRIVATE
    JUCE_ASIO=1
    JUCE_WASAPI=1
    JUCE_DIRECTSOUND=0
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_VST=0
    JUCE_WEB_BROWSER=1
    JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1
    JUCE_USE_CURL=0
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:VocalLive,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:VocalLive,JUCE_VERSION>")
target_link_libraries(VocalLive PRIVATE
    juce::juce_audio_utils
    juce::juce_gui_extra
    juce::juce_dsp
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
    dwmapi)

# The UI is plain files next to the exe, served through the WebView resource provider.
add_custom_command(TARGET VocalLive POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/ui" "$<TARGET_FILE_DIR:VocalLive>/ui")
