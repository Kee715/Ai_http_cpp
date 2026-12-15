add_executable(http_request_test http_request_test.cpp)
target_link_libraries(http_request_test PRIVATE http_framework)
add_test(NAME http_request_test COMMAND http_request_test)

add_executable(router_test router_test.cpp)
target_link_libraries(router_test PRIVATE http_framework)
add_test(NAME router_test COMMAND router_test)

add_executable(model_protocol_test model_protocol_test.cpp)
target_link_libraries(model_protocol_test PRIVATE chat_model)
add_test(NAME model_protocol_test COMMAND model_protocol_test)
set_tests_properties(model_protocol_test PROPERTIES
    ENVIRONMENT "AI_USER_STORE=memory;AI_MODEL_CONFIG_DIR=${CMAKE_BINARY_DIR}/test-model-config"
)
