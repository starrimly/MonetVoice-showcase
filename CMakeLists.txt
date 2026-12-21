cmake_minimum_required(VERSION 3.21)
project(MonetVoice VERSION 3.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

if(MSVC)
    add_compile_options(/utf-8 /EHsc /W3 /permissive- /Zc:__cplusplus)
    add_compile_definitions(NOMINMAX UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
endif()

find_package(Qt6 6.6 REQUIRED COMPONENTS
    Core
    Gui
    Widgets
    Network
    Multimedia
)

add_executable(MonetVoice WIN32
    src/main.cpp
    src/theme/MonetPalette.h
    src/theme/ThemeManager.h
    src/theme/ThemeManager.cpp
    src/theme/WindowBackdrop.h
    src/theme/WindowBackdrop.cpp
    src/theme/MaterialIcons.h
    src/theme/MaterialWidgets.h
    src/theme/MaterialWidgets.cpp
    src/audio/StreamAudioPlayer.h
    src/audio/StreamAudioPlayer.cpp
    src/audio/MicVoiceCapturer.h
    src/audio/MicVoiceCapturer.cpp
    src/core/SecurityAndLog.h
    src/core/SecurityAndLog.cpp
    src/core/SessionStore.h
    src/core/SessionStore.cpp
    src/core/BackendManager.h
    src/core/BackendManager.cpp
    src/core/TtsStreamClient.h
    src/core/TtsStreamClient.cpp
    src/core/DialogueSpeech.h
    src/core/DialogueSpeech.cpp
    src/core/LlmChatClient.h
    src/core/LlmChatClient.cpp
    src/audio/EchoCanceller.cpp
    src/core/ConversationController.cpp
    src/ui/CompanionTools.cpp
    src/ui/EnginePanel.cpp
    src/ui/ProsodyTools.cpp
    src/ui/MainWindow.h
    src/ui/MainWindow.cpp
    resources/monetvoice.rc
)

target_compile_definitions(MonetVoice PRIVATE MONETVOICE_VERSION="${PROJECT_VERSION}")
target_include_directories(MonetVoice PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(MonetVoice PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    Qt6::Multimedia
    dwmapi
    crypt32
)

include(CTest)
if(BUILD_TESTING)
    add_executable(VoiceClientTest
        tests/VoiceClientTest.cpp
        src/core/DialogueSpeech.cpp
        src/core/TtsStreamClient.cpp
        src/audio/StreamAudioPlayer.cpp
    )
    target_include_directories(VoiceClientTest PRIVATE src)
    target_link_libraries(VoiceClientTest PRIVATE Qt6::Core Qt6::Network Qt6::Multimedia)
    add_test(NAME VoiceClient COMMAND VoiceClientTest)
    add_executable(CompanionTest tests/CompanionTest.cpp src/core/SessionStore.cpp src/core/SecurityAndLog.cpp)
    target_include_directories(CompanionTest PRIVATE src)
    target_link_libraries(CompanionTest PRIVATE Qt6::Core crypt32)
    add_test(NAME Companion COMMAND CompanionTest)
    foreach(name AudioPipelineTest DeviceCheck)
        add_executable(${name} tests/${name}.cpp src/audio/EchoCanceller.cpp
            src/audio/MicVoiceCapturer.cpp src/audio/StreamAudioPlayer.cpp)
        target_include_directories(${name} PRIVATE src)
        target_link_libraries(${name} PRIVATE Qt6::Core Qt6::Multimedia)
    endforeach()
    add_test(NAME AudioPipeline COMMAND AudioPipelineTest)
    add_library(ConversationCheckCore STATIC src/core/ConversationController.cpp
        src/core/LlmChatClient.cpp src/core/TtsStreamClient.cpp src/core/DialogueSpeech.cpp
        src/core/SecurityAndLog.cpp src/audio/MicVoiceCapturer.cpp src/audio/StreamAudioPlayer.cpp
        src/audio/EchoCanceller.cpp)
    target_include_directories(ConversationCheckCore PUBLIC src)
    target_link_libraries(ConversationCheckCore PUBLIC Qt6::Core Qt6::Network Qt6::Multimedia crypt32)
    add_executable(ConversationTest tests/ConversationTest.cpp)
    target_link_libraries(ConversationTest PRIVATE ConversationCheckCore)
    add_test(NAME Conversation COMMAND ConversationTest)
    # Requires explicit opt-in to a real model call. Never include it in ctest.
    add_executable(LiveConversationCheck tests/LiveConversationCheck.cpp)
    target_link_libraries(LiveConversationCheck PRIVATE ConversationCheckCore)
endif()
