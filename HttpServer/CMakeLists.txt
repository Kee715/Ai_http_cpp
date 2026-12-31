find_path(MUDUO_INCLUDE_DIR muduo/net/TcpServer.h REQUIRED)
find_library(MUDUO_NET muduo_net REQUIRED)
find_library(MUDUO_BASE muduo_base REQUIRED)

add_library(http_framework STATIC
    src/http/HttpRequest.cpp
    src/http/HttpContext.cpp
    src/http/HttpResponse.cpp
    src/http/HttpDispatcher.cpp
    src/http/HttpResponseWriter.cpp
    src/http/HttpServer.cpp
    src/router/Router.cpp
    src/middleware/MiddlewareChain.cpp
    src/middleware/RequestLogMiddleware.cpp
    src/middleware/CorsMiddleware.cpp
    src/concurrency/TaskExecutor.cpp
)

target_include_directories(http_framework PUBLIC
    include
    ${MUDUO_INCLUDE_DIR}
    ${Boost_INCLUDE_DIRS}
)
target_link_libraries(http_framework PUBLIC
    ${MUDUO_NET}
    ${MUDUO_BASE}
    Threads::Threads
)
