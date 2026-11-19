#pragma once

#include<string>
#include<unordered_map>

struct HttpRequest{
    std::string method;
    std::string path;
    std::string version;

    // 路由参数与原始查询字符串；路径参数保持 URL 编码形式。
    std::unordered_map<std::string, std::string> pathParams;
    std::string query;

    std::unordered_map<std::string,std::string> headers;

    std::string body;

    // POST /chat/send HTTP/1.1
    // Content-Length: 16

    // {"question":"x"}
};