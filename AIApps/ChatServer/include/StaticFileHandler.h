#pragma once
//专门把网页文件发给浏览器，ip:host 一进去的第一个html
#include "http/HttpRequest.h"
#include "http/HttpResponse.h"

#include <string>
//固定静态文件处理器
//文件路径和类型由服务器处理时指定
class StaticFileHandler{
public:
    //静态文件处理器
    StaticFileHandler(std::string filePath,std::string contentType);
    //读取文件，构造http响应
    HttpResponse handle(const HttpRequest& request)const;

private:
    std::string filePath_;     // 要发哪个本地文件（例如 "AIApps/WebClient/index.html"）
    std::string contentType_;  // 告诉浏览器它是什么类型（例如 "text/html; charset=utf-8"）
};