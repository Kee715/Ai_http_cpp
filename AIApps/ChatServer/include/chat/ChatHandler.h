#pragma once

#include "http/HttpRequest.h"
#include "http/HttpResponse.h"
#include "chat/ChatSessionManager.h"
#include "tools/ToolRegistry.h"

#include <memory>
#include <functional>
#include <mutex>
#include <unordered_map>

class ChatHandler{
public:
    HttpResponse createSession(const HttpRequest& request,const std::string& username);

    HttpResponse listSessions(const HttpRequest& request,const std::string& username);

    HttpResponse handle(const HttpRequest& request,const std::string& username);
    HttpResponse stream(const HttpRequest& request, const std::string& username);

    HttpResponse history(const HttpRequest& request,const std::string& username);

    HttpResponse clear(const HttpRequest& request,const std::string& username);
    HttpResponse remove(const HttpRequest& request, const std::string& username);

    HttpResponse getModelSettings(const HttpRequest& request,const std::string& username);

    // 读取、保存和删除用户自定义模型，不回传 API Key。
    HttpResponse getCustomModel(const HttpRequest&, const std::string& username);
    HttpResponse setCustomModel(const HttpRequest&, const std::string& username);
    HttpResponse clearCustomModel(const HttpRequest&, const std::string& username);
    HttpResponse discoverModels(const HttpRequest&, const std::string& username);
    
private:
    HttpResponse completeChat(const HttpRequest& request, const std::string& username,
                              const std::function<void(const std::string&)>& onText,
                              const std::function<void(const std::string&)>& onTitle = {});
    // 取得单会话互斥量，弱引用避免已完成会话的锁永久占用内存。
    std::shared_ptr<std::mutex> sessionMutex(const std::string& id);
    std::mutex stateMutex_;
    std::mutex sessionLocksMutex_;
    std::unordered_map<std::string, std::weak_ptr<std::mutex>> sessionLocks_;

    ChatSessionManager sessions_;

    ToolRegistry tools_;
};
