add_executable(http_request_test http_request_test.cpp)
target_link_libraries(http_request_test PRIVATE http_framework)
add_test(NAME http_request_test COMMAND http_request_test)

add_executable(router_test router_test.cpp)
target_link_libraries(router_test PRIVATE http_framework)
add_test(NAME router_test COMMAND router_test)

find_package(OpenSSL REQUIRED COMPONENTS Crypto)
add_executable(auth_session_test
    auth_session_test.cpp
    ../AIApps/ChatServer/src/auth/AuthHandler.cpp
)
target_include_directories(auth_session_test PRIVATE ../AIApps/ChatServer/include)
target_compile_features(auth_session_test PRIVATE cxx_std_20)
target_link_libraries(auth_session_test PRIVATE http_framework chat_json OpenSSL::Crypto)
add_test(NAME auth_session_test COMMAND auth_session_test)

add_executable(model_protocol_test model_protocol_test.cpp)
target_link_libraries(model_protocol_test PRIVATE chat_model)
add_test(NAME model_protocol_test COMMAND model_protocol_test)

add_executable(generation_queue_test
    generation_queue_test.cpp
    ../AIApps/ChatServer/src/chat/GenerationQueue.cpp
)
target_compile_features(generation_queue_test PRIVATE cxx_std_20)
target_include_directories(generation_queue_test PRIVATE ../AIApps/ChatServer/include ${Boost_INCLUDE_DIRS})
target_link_libraries(generation_queue_test PRIVATE Threads::Threads)
add_test(NAME generation_queue_test COMMAND generation_queue_test)
set_tests_properties(generation_queue_test PROPERTIES TIMEOUT 10)

add_executable(context_summaries_test
    context_summaries_test.cpp
    ../AIApps/ChatServer/src/chat/ContextSummaries.cpp
    ../AIApps/ChatServer/src/chat/GenerationQueue.cpp
)
target_include_directories(context_summaries_test PRIVATE ../AIApps/ChatServer/include)
target_link_libraries(context_summaries_test PRIVATE chat_model Threads::Threads)
add_test(NAME context_summaries_test COMMAND context_summaries_test)
set_tests_properties(context_summaries_test PROPERTIES TIMEOUT 10)
