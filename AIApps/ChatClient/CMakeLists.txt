find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets Network)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets Network)

add_executable(ai_chat_client
    main.cpp
    ChatWindow.cpp
    network/ApiClient.cpp
    network/StreamParser.cpp
    chat/ChatManager.cpp
    chat/SessionManager.cpp
    ui/LoginPage.cpp
    ui/ChatPage.cpp
    ui/SessionList.cpp
    ui/ConversationView.cpp
    ui/MessageWidget.cpp
    ui/SettingsDialog.cpp
    resources.qrc
)
set_target_properties(ai_chat_client PROPERTIES AUTOMOC ON AUTORCC ON)
target_include_directories(ai_chat_client PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(ai_chat_client PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Network
)
