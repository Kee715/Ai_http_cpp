#include "ChatServer.h"

#include <muduo/net/EventLoop.h>
#include <curl/curl.h>
#include <iostream>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <exception>

int main(){
    unsigned short port = 8080;
    if (const char* configured = std::getenv("AI_HTTP_PORT")) {
        unsigned int parsed = 0;
        const auto result = std::from_chars(configured, configured + std::strlen(configured), parsed);
        if (result.ec != std::errc{} || *result.ptr != '\0' || parsed == 0 || parsed > 65535) {
            std::cerr << "Invalid AI_HTTP_PORT\n";
            return 1;
        }
        port = static_cast<unsigned short>(parsed);
    }
    //curl为ai接口做准备
    if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK){
        std::cerr<<"Failed to initialize libcurl\n";
        return 1;
    }
    try {
        muduo::net::EventLoop loop;
        ChatServer server(&loop,port);

        server.start();
        std::cout<<"Listening on http://127.0.0.1:"<<port<<"\n";

        loop.loop();
    } catch (const std::exception& error) {
        std::cerr << "Chat server stopped: " << error.what() << '\n';
        curl_global_cleanup();
        return 1;
    }
    curl_global_cleanup();//清理全局资源
    return 0;
}
