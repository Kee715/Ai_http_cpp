find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets Network)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets Network)

add_executable(ai_chat_client
    main.cpp
    ChatWindow.cpp
    resources.qrc
)
set_target_properties(ai_chat_client PROPERTIES AUTORCC ON)
target_link_libraries(ai_chat_client PRIVATE
    Qt${QT_VERSION_MAJOR}::Widgets
    Qt${QT_VERSION_MAJOR}::Network
)
