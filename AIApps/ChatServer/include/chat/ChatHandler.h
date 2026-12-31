#pragma once

#include "http/HttpRequest.h"
#include "http/HttpResponse.h"
#include "chat/ChatSessionManager.h"
#include "tools/ToolRegistry.h"

#include "chat/GenerationQueue.h"
#include "chat/ContextSummaries.h"
#include <mutex>


class ChatHandler{
public:
    ~ChatHandler() { drain(); }
    void drain() { generations_.drain(); background_.drain(); }
    HttpResponse createSession(const HttpRequest& request,const std::string& username);

    HttpResponse listSessions(const HttpRequest& request,const std::string& username);

    HttpResponse stream(const HttpRequest& request, const std::string& username);

    HttpResponse history(const HttpRequest& request,const std::string& username);

    HttpResponse remove(const HttpRequest& request, const std::string& username);

    HttpResponse getModelSettings(const HttpRequest& request,const std::string& username);

    // 读取、保存和删除用户自定义模型，不回传 API Key。
    HttpResponse getCustomModel(const HttpRequest&, const std::string& username);
    HttpResponse setCustomModel(const HttpRequest&, const std::string& username);
    HttpResponse clearCustomModel(const HttpRequest&, const std::string& username);
    HttpResponse discoverModels(const HttpRequest&, const std::string& username);
    
private:
    struct Generation {
        std::string sessionId;
        std::string text;
        std::string username;
        HttpResponse::StreamWriter write;
    };
    
    boost::asio::awaitable<void> sendReply(const Generation& job);

    void scheduleTitle(const std::string& sessionId, const std::string& username,
                       const UserModelConfig& config);

    std::mutex stateMutex_;
    ChatSessionManager sessions_;

    ToolRegistry tools_;
    GenerationQueue background_{1, 4};//生成标题，压缩历史摘要
    ContextSummaries summaries_{background_, sessions_};
    GenerationQueue generations_{4, 128};//生成用户回答
};
