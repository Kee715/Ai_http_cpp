#pragma once 

#include <string>
#include <map>
#include <functional>
//负责描述响应，并把它转化为http报文
class HttpResponse{
public:
    using StreamWriter = std::function<void(const std::string&)>;
    // 异步生成结束时调用 finish。失败中断时不再复用连接。
    using StreamFinish = std::function<void(bool)>;
    using StreamBody = std::function<void(StreamWriter, StreamFinish)>;
    HttpResponse(
        int status,
        std::string reason,
        std::string body
    );

    //添加响应头
    void addHeader(
        const std::string& name,
        const std::string& value
    );

    void setCookie(const std::string& cookie);
    void setContentType(const std::string& contentType);
    void setStream(StreamBody stream);
    
    std::string serialize(bool keepAlive = false, bool headOnly = false) const;

    const StreamBody& stream() const { return stream_; }
    int status() const { return status_; }
    const std::string& body() const { return body_; }

private:
    int status_;
    std::string reason_;

    std::string contentType_ = "application/json;charset=utf-8";
    std::map<std::string, std::string> extraHeaders_;

    std::string body_;

    StreamBody stream_;//流式响应
    std::string cookie_;

   

//      HTTP/1.1 200 OK
//      Content-Type: text/plain
//      Content-Length: 5
//      Connection: close
//      Set-Cookie: session=abc
//      X-Example: demo

//      Hello
};
