#pragma once

#include<string>
#include<unordered_map>

struct HttpRequest{
    std::string method;
    std::string path;
    std::string version;

    std::unordered_map<std::string, std::string> pathParams;//从路由规则键值对。路由路径：参数名
    std::string query; //路径问号之后的参数

    std::unordered_map<std::string,std::string> headers;

    std::string body;

    // POST /chat/send?42 HTTP/1.1
    // Content-Length: 16

    // {"question":"x"}
};