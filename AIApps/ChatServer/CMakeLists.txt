find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_path(NLOHMANN_JSON_INCLUDE_DIR nlohmann/json.hpp REQUIRED)
find_path(MYSQLCPP_INCLUDE_DIR mysql_driver.h REQUIRED)
find_library(MYSQLCPP_LIBRARY mysqlcppconn REQUIRED)

set(SIMPLE_AMQP_ROOT "${PROJECT_SOURCE_DIR}/.deps" CACHE PATH "SimpleAmqpClient installation prefix")
if(SIMPLE_AMQP_ROOT STREQUAL "")
    set(SIMPLE_AMQP_ROOT "${PROJECT_SOURCE_DIR}/.deps" CACHE PATH "SimpleAmqpClient installation prefix" FORCE)
endif()
find_path(SIMPLE_AMQP_INCLUDE_DIR SimpleAmqpClient/SimpleAmqpClient.h
    HINTS "${SIMPLE_AMQP_ROOT}/include" REQUIRED)
find_library(SIMPLE_AMQP_LIBRARY SimpleAmqpClient
    HINTS "${SIMPLE_AMQP_ROOT}/lib" REQUIRED)

add_library(chat_json STATIC src/common/BoostJson.cpp)
target_include_directories(chat_json PUBLIC ${Boost_INCLUDE_DIRS})

add_library(chat_storage STATIC
    src/storage/DbConnectionPool.cpp
    src/storage/ChatHistoryStorage.cpp
)
target_include_directories(chat_storage PUBLIC include ${MYSQLCPP_INCLUDE_DIR})
target_link_libraries(chat_storage PUBLIC chat_json ${MYSQLCPP_LIBRARY} Threads::Threads)

add_library(chat_model STATIC
    src/model/ModelProtocol.cpp
    src/model/ModelStream.cpp
    src/model/ModelHttpClient.cpp
    src/model/UserModelConfig.cpp
)
target_include_directories(chat_model PUBLIC include PRIVATE ${NLOHMANN_JSON_INCLUDE_DIR})
target_link_libraries(chat_model
    PUBLIC chat_json
    PRIVATE chat_storage CURL::libcurl OpenSSL::Crypto
)

add_library(chat_events STATIC
    src/messaging/ChatEventPublisher.cpp
    src/messaging/RabbitMqConnection.cpp
)
target_include_directories(chat_events PUBLIC include ${SIMPLE_AMQP_INCLUDE_DIR})
target_link_libraries(chat_events PUBLIC ${SIMPLE_AMQP_LIBRARY})

add_executable(ai_http_server
    src/main.cpp
    src/ChatServer.cpp
    src/StaticFileHandler.cpp
    src/auth/AuthHandler.cpp
    src/auth/UserRepository.cpp
    src/chat/ChatHandler.cpp
    src/chat/ChatQuery.cpp
    src/chat/ChatService.cpp
    src/chat/ChatSessionManager.cpp
    src/model/AIClient.cpp
    src/tools/ToolRegistry.cpp
    src/tools/McpWebSearch.cpp
    src/tools/BailianKnowledge.cpp
)
target_include_directories(ai_http_server PRIVATE ${NLOHMANN_JSON_INCLUDE_DIR})
target_link_libraries(ai_http_server PRIVATE
    http_framework
    chat_storage
    chat_events
    chat_model
    CURL::libcurl
    OpenSSL::Crypto
)
target_compile_definitions(ai_http_server PRIVATE
    CHAT_RESOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../WebClient"
)

add_executable(chat_history_consumer programs/chat_history_consumer.cpp)
target_link_libraries(chat_history_consumer PRIVATE chat_storage chat_events)

add_executable(chat_event_consumer
    programs/chat_event_consumer.cpp
    src/messaging/ChatEventStore.cpp
)
target_link_libraries(chat_event_consumer PRIVATE chat_events chat_storage chat_json)

add_executable(replay_chat_event programs/replay_chat_event.cpp)
target_link_libraries(replay_chat_event PRIVATE chat_events)

