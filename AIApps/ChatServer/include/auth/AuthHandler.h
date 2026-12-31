#pragma once

#include "http/HttpRequest.h"
#include "http/HttpResponse.h"
#include "auth/UserRepository.h"

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
//注册和登录管理器
class AuthHandler{
    using Clock = std::chrono::steady_clock;
public:
    explicit AuthHandler(std::function<Clock::time_point()> now = Clock::now)
        : now_(std::move(now)) {}

    //注册
    HttpResponse registerUser(const HttpRequest& request);
    //验证用户名和密码，成功后创建登录会话
    HttpResponse login(const HttpRequest& request);
    //销毁cookie对应的登录会话
    HttpResponse logout(const HttpRequest& request);
    //查询cookie对应的登录用户
    HttpResponse me(const HttpRequest& request);

    //根据cookie返回username
    bool authenticatedUser(const HttpRequest& request,std::string& username);
    void renewSession(const HttpRequest& request, HttpResponse& response);
    std::size_t removeExpiredSessions();
private:

    //一个登录会话
    struct LoginSession{
        std::string username;
        Clock::time_point expireAt;
    };

    // 调用方持有 sessionsMutex_，返回的指针只在锁内使用。
    LoginSession* activeSession(const std::string& token, Clock::time_point now);

    std::function<Clock::time_point()> now_;
    UserRepository users_;

    std::mutex sessionsMutex_;
    std::map<std::string,LoginSession>sessions_;//从随机令牌到登录会话
};
