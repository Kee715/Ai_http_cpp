#include "ChatServer.h"
#include "model/ModelHttpClient.h"

#include <muduo/net/EventLoop.h>
#include <curl/curl.h>
#include <iostream>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <exception>

int main(){
    unsigned short port = 8080;
    //curl为ai接口做准备
    if(curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK){
        std::cerr<<"Failed to initialize libcurl\n";
        return 1;
    }
    int exitCode = 0;
    try {
        muduo::net::EventLoop loop;
        ChatServer server(&loop,port);

        server.start();
        std::cout<<"Listening on http://127.0.0.1:"<<port<<"\n";

        loop.loop();
    } catch (const std::exception& error) {
        std::cerr << "Chat server stopped: " << error.what() << '\n';
        exitCode = 1;
    }
    clearModelConnections();
    curl_global_cleanup();//清理全局资源
    return exitCode;
}
