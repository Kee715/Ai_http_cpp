find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_path(NLOHMANN_JSON_INCLUDE_DIR nlohmann/json.hpp REQUIRED)
find_path(MYSQLCPP_INCLUDE_DIR mysql_driver.h REQUIRED)
find_library(MYSQLCPP_LIBRARY mysqlcppconn REQUIRED)

add_library(chat_json STATIC src/common/BoostJson.cpp)
target_include_directories(chat_json PUBLIC ${Boost_INCLUDE_DIRS})

add_library(chat_storage STATIC
    src/storage/DbConnectionPool.cpp
    src/storage/ChatHistoryStorage.cpp
)
target_include_directories(chat_storage PUBLIC include ${MYSQLCPP_INCLUDE_DIR})
target_link_libraries(chat_storage PUBLIC ${MYSQLCPP_LIBRARY} Threads::Threads)

add_library(chat_model STATIC
    src/model/ModelProtocol.cpp
    src/model/ModelStream.cpp
    src/model/ModelHttpClient.cpp
    src/model/UserModelConfig.cpp
)
target_compile_features(chat_model PUBLIC cxx_std_20)
target_include_directories(chat_model PUBLIC include PRIVATE ${NLOHMANN_JSON_INCLUDE_DIR})
target_link_libraries(chat_model
    PUBLIC chat_json
    PRIVATE chat_storage CURL::libcurl OpenSSL::Crypto
)

add_executable(ai_http_server
    src/main.cpp
    src/ChatServer.cpp
    src/StaticFileHandler.cpp
    src/auth/AuthHandler.cpp
    src/auth/UserRepository.cpp
    src/chat/ChatHandler.cpp
    src/chat/GenerationQueue.cpp
    src/chat/ContextSummaries.cpp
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
    chat_model
    CURL::libcurl
    OpenSSL::Crypto
)
target_compile_definitions(ai_http_server PRIVATE
    CHAT_RESOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../WebClient"
)
