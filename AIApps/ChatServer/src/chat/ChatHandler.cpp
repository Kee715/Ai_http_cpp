#include "chat/ChatHandler.h"
#include "chat/ChatService.h"
#include "model/ModelHttpClient.h"
#include "model/UserModelConfig.h"
#include "messaging/ChatEventPublisher.h"

#include <boost/json.hpp>
#include <openssl/rand.h>

#include <exception>
#include <string>
#include <iostream>
#include <stdexcept>

namespace {
std::string makeEventId(){//eventid随机生成函数
    unsigned char bytes[16];

    if(RAND_bytes(bytes,sizeof bytes)!=1){
        throw std::runtime_error("cannot generate event id");
    }

    constexpr char hex[]="0123456789abcdef";

    std::string id;
    id.reserve(32);


    for (unsigned char byte : bytes) {
        id += hex[byte >> 4];
        id += hex[byte & 15];
    }

    return id;
}

/**
 * 从 JSON 对象中读取一个非空字符串字段。
 *
 * @param object JSON 对象。
 * @param name 字段名称。
 * @param result 成功时写入读取到的字符串。
 * @return 字段存在且为非空字符串时返回 true。
 */
bool stringField(
    const boost::json::object& object,
    const char* name,
    std::string& result
){
    const auto* value = object.if_contains(name);

    if(!value||
        !value->is_string()||
        value->as_string().empty()){
        return false;
    }

    const auto& text = value->as_string();

    result.assign(text.c_str(),text.size());

    return true;
}
/**
 * 动态路由直接取路径参数，其他接口从 JSON 正文读取 sessionId。
 *
 * 正文不是合法 JSON 对象，或 sessionId 不合法时返回 false。
 */
bool readSessionId(
    const HttpRequest& request,
    std::string& sessionId
){
    const auto& params = request.pathParams();
    const auto it = params.find("sessionId");
    if (it != params.end()) {
        sessionId = it->second;
        return !sessionId.empty();
    }

    boost::system::error_code ec;

    const auto data = boost::json::parse(request.body(),ec);

    return !ec&&data.is_object()&&
            stringField(data.as_object(),"sessionId",sessionId);
}

HttpResponse invalidBody(){
    return HttpResponse(
        400,
        "Bad Request",
        R"({"error":"invalid request body"})"
    );
}

HttpResponse missingSession() {
    return HttpResponse(
        404,
        "Not Found",
        R"({"error":"session not found"})"
    );
}

UserModelConfig readModelConnection(const boost::json::object& object, const std::string& username, bool requireModel) {
    UserModelConfig config;
    if (!stringField(object, "baseUrl", config.baseUrl)) throw ModelConfigInputError("请输入 HTTPS Base URL");
    if (requireModel && !stringField(object, "model", config.model))
        throw ModelConfigInputError("请选择模型或输入模型 ID");
    if (const auto* protocol = object.if_contains("protocol")) {
        try {
            if (!protocol->is_string()) throw std::invalid_argument("invalid model protocol");
            config.protocol = parseProtocol(std::string(protocol->as_string()));
        } catch (const std::invalid_argument&) {
            throw ModelConfigInputError("请选择 OpenAI 或 Anthropic 协议");
        }
    }
    const auto* key = object.if_contains("apiKey");
    if (!key || !key->is_string()) throw ModelConfigInputError("请输入有效的 API Key");
    config.apiKey = std::string(key->as_string());
    ValidatedModelEndpoint endpoint;
    try {
        endpoint = UserModelConfigStore::validateEndpoint(config.baseUrl, false, config.protocol);
    } catch (const std::runtime_error& error) {
        throw ModelConfigInputError(error.what());
    }
    if (config.apiKey.empty()) {
        UserModelConfig existing;
        if (!UserModelConfigStore::load(username, existing)) throw ModelConfigInputError("请输入 API Key");
        if (existing.protocol != config.protocol ||
            UserModelConfigStore::validateEndpoint(existing.baseUrl, false, existing.protocol).url != endpoint.url)
            throw ModelConfigInputError("更换 Base URL 或协议后，请重新输入 API Key");
        config.apiKey = existing.apiKey;
    }
    if (config.apiKey.size() > 2048 || config.apiKey.find_first_of("\r\n") != std::string::npos ||
        config.apiKey.find('\0') != std::string::npos) throw ModelConfigInputError("请输入有效的 API Key");
    return config;
}

HttpResponse modelInputError(const ModelConfigInputError& error) {
    return HttpResponse(400, "Bad Request", boost::json::serialize(boost::json::object{{"error", error.what()}}));
}

HttpResponse modelResponse(const boost::json::object& body) {
    HttpResponse response(200, "OK", boost::json::serialize(body));
    response.addHeader("Cache-Control", "no-store");
    return response;
}

HttpResponse customModelResponse(const UserModelConfig& config, bool configured) {
    return modelResponse({{"configured", configured}, {"baseUrl", config.baseUrl}, {"model", config.model},
                          {"hasKey", configured}, {"protocol", protocolName(config.protocol)}});
}
}//namespace
// curl --noproxy '*' -i http://127.0.0.1:8080/chat/send \
//   -H 'Content-Type: application/json' \
//   -d '{"question":"什么是 HTTP？"}'


HttpResponse ChatHandler::getModelSettings(
    const HttpRequest&,
    const std::string& username
) {
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        UserModelConfig config;
        const bool configured = UserModelConfigStore::load(username, config);
        return modelResponse({{"mode", configured ? "custom" : "mock"},
                              {"source", configured ? "user" : "default"}, {"model", config.model}});
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"model config unavailable"})");
    }
}

HttpResponse ChatHandler::getCustomModel(const HttpRequest&, const std::string& username) {
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        UserModelConfig config;
        const bool found = UserModelConfigStore::load(username, config);
        return customModelResponse(config, found);
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"model config unavailable"})");
    }
}

HttpResponse ChatHandler::setCustomModel(const HttpRequest& request, const std::string& username) {
    if (request.body().size() > 8192) return invalidBody();
    boost::system::error_code ec;
    const auto data = boost::json::parse(request.body(), ec);
    if (ec || !data.is_object()) return invalidBody();
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        const auto config = readModelConnection(data.as_object(), username, true);
        UserModelConfigStore::save(username, config);
        return customModelResponse(config, true);
    } catch (const ModelConfigInputError& error) {
        return modelInputError(error);
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"暂时无法保存 API 配置"})");
    }
}

HttpResponse ChatHandler::discoverModels(const HttpRequest& request, const std::string& username) {
    if (request.body().size() > 8192) return invalidBody();
    boost::system::error_code error;
    const auto data = boost::json::parse(request.body(), error);
    if (error || !data.is_object()) return invalidBody();
    UserModelConfig config;
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        config = readModelConnection(data.as_object(), username, false);
    } catch (const ModelConfigInputError& error) {
        return modelInputError(error);
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"暂时无法读取已保存的 API 配置"})");
    }
    try {
        boost::json::array models;
        for (const auto& model : listAvailableModels(config))
            models.push_back(boost::json::object{{"id", model.id}, {"name", model.name}});
        HttpResponse response(200, "OK", boost::json::serialize(boost::json::object{{"models", models}}));
        response.addHeader("Cache-Control", "no-store");
        return response;
    } catch (const ModelHttpError& error) {
        std::string message = "无法获取模型列表，可手动输入模型名称。";
        if (error.status == 401 || error.status == 403) message = "模型服务拒绝访问，请检查 API Key 和权限。";
        else if (error.status == 404 || error.status == 405) message = "该地址未提供模型列表接口，请手动输入模型名称。";
        else if (error.status == 429) message = "模型服务请求过于频繁，请稍后重试或手动输入模型名称。";
        return HttpResponse(502, "Bad Gateway", boost::json::serialize(boost::json::object{{"error", message}}));
    } catch (const std::exception&) {
        return HttpResponse(502, "Bad Gateway", R"({"error":"模型列表不可用；服务商可能不支持查询，请手动输入模型名称。"})");
    }
}

HttpResponse ChatHandler::clearCustomModel(const HttpRequest&, const std::string& username) {
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        UserModelConfigStore::remove(username);
        return HttpResponse(200, "OK", R"({"success":true})");
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"model config unavailable"})");
    }
}

HttpResponse ChatHandler::createSession(const HttpRequest& request,const std::string& username){//创建会话
    try{
        std::lock_guard<std::mutex> lock(stateMutex_);
        const auto id = sessions_.create(username);

        boost::json::object result;

        result["success"] = true;
        result["sessionId"]=id;
        result["title"] = newChatTitle;

        return HttpResponse(
            200,
            "OK",
            boost::json::serialize(result)
        );
    }catch (const ChatStorageError&) {
        // 交给 ChatServer 统一返回 503。
        throw;
    }catch(const std::exception&){
        return HttpResponse(
            500,
            "Internal Server Error",
            R"({"error":"cannot create session"})"
        );
    }
}

HttpResponse ChatHandler::listSessions(const HttpRequest& request,const std::string& username){
    std::lock_guard<std::mutex> lock(stateMutex_);
    boost::json::array ids;
    boost::json::array entries;

    for (const auto& session : sessions_.list(username)) {
        ids.emplace_back(session.id);
        entries.emplace_back(boost::json::object{{"id", session.id}, {"title", session.title}});
    }

    boost::json::object result;

    result["sessionIds"]=ids;
    result["sessions"] = entries;

    return HttpResponse(
        200,
        "OK",
        boost::json::serialize(result)
    );
}

// 同一个会话的问答和清空操作必须串行，避免旧快照覆盖新消息。
std::shared_ptr<std::mutex> ChatHandler::sessionMutex(const std::string& id) {
    std::lock_guard<std::mutex> lock(sessionLocksMutex_);
    if (sessionLocks_.size() >= 256) {
        for (auto it = sessionLocks_.begin(); it != sessionLocks_.end();) {
            if (it->second.expired()) it = sessionLocks_.erase(it);
            else ++it;
        }
    }
    auto& entry = sessionLocks_[id];
    auto mutex = entry.lock();
    if (!mutex) { mutex = std::make_shared<std::mutex>(); entry = mutex; }
    return mutex;
}

HttpResponse ChatHandler::handle(const HttpRequest& request, const std::string& username) {
    return completeChat(request, username, {});
}

HttpResponse ChatHandler::stream(const HttpRequest& request, const std::string& username) {
    HttpResponse response(200, "OK", "");
    response.setContentType("application/x-ndjson; charset=utf-8");
    response.addHeader("Cache-Control", "no-store");
    response.addHeader("X-Accel-Buffering", "no");
    response.setStream([this, request, username](const HttpResponse::StreamWriter& write) {
        const auto event = [&](const boost::json::object& body) { write(boost::json::serialize(body) + "\n"); };
        try {
            const auto result = completeChat(request, username, [&](const std::string& text) {
                event({{"type", "delta"}, {"text", text}});
            }, [&](const std::string& title) {
                event({{"type", "delta"}, {"text", ""}, {"title", title}});
            });
            auto body = boost::json::parse(result.body()).as_object();
            body["type"] = result.status() == 200 ? "done" : "error";
            if (result.status() != 200) body["status"] = result.status();
            event(body);
        } catch (const ChatStorageError&) {
            event({{"type", "error"}, {"status", 503}, {"error", "chat storage unavailable"}});
        } catch (const std::exception&) {
            event({{"type", "error"}, {"status", 500}, {"error", "request failed"}});
        }
    });
    return response;
}

HttpResponse ChatHandler::completeChat(const HttpRequest& request, const std::string& username,
                                       const std::function<void(const std::string&)>& onText,
                                       const std::function<void(const std::string&)>& onTitle) {
     boost::system::error_code ec;

    const auto data =boost::json::parse(request.body(), ec);//请求解析为json

    std::string sessionId;
    std::string text;

    if (ec || !data.is_object()||
        !stringField(data.as_object(),"sessionId",sessionId)||
        !stringField(data.as_object(),"question",text)) {
        return invalidBody();
    }

    // 无效 ID 不进入锁表；具体范围和归属仍由会话管理器验证。
    if (sessionId.size() > 20 || sessionId.front() == '0' ||
        sessionId.find_first_not_of("0123456789") != std::string::npos) return missingSession();
    const auto sessionGuard = sessionMutex(sessionId);
    std::unique_lock<std::mutex> serial(*sessionGuard);
    std::vector<ChatMessage> pending;
    std::optional<std::string> title;
    {
        // 保护共享的会话容器；复制历史后立即释放，不持锁等待模型。
        std::lock_guard<std::mutex> lock(stateMutex_);
        auto* session = sessions_.find(sessionId, username);
        if (!session) return missingSession();
        title = sessions_.setInitialTitle(*session, text);
        if (!title) return missingSession();
        pending = session->messages;
    }
    pending.push_back({"user",text});
    if (onTitle) onTitle(*title);

    std::string answer;
    
    if(text=="/time"){
        try{
            answer = "当前服务时间： "+ tools_.invoke("get_time",{});
            if (onText) onText(answer);
        }catch (const std::exception&) {
            return HttpResponse(
                503,
                "Service Unavailable",
                R"({"error":"tool unavailable"})"
            );
        }
    } else {
        try {
            const ChatService service = [&] {
                std::lock_guard<std::mutex> lock(stateMutex_);
                return ChatService(username);
            }();
            answer = service.ask(pending, tools_, onText);
        } catch (const AIConfigError& error) {
            boost::json::object body;

            body["error"] = error.what();

            return HttpResponse(
                503,
                "Service Unavailable",
                boost::json::serialize(body)
            );
        } catch (const AIRequestError&) {
            return HttpResponse(
                502,
                "Bad Gateway",
                R"({"error":"AI request failed"})"
            );
        }
    }

    pending.push_back({"assistant",answer});

    boost::json::object result;

    result["success"] = true;
    result["sessionId"] = sessionId;
    result["answer"] = answer;
    result["title"] = *title;
    HttpResponse response(
        200,
        "OK",
        boost::json::serialize(result)
    );

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (!sessions_.save(sessionId, username, pending)) return missingSession();
    }

    // 聊天保存成功后，按配置尝试发布事件。
    if (ChatEventPublisher::enabled()) {//是否启动发布事件？
        try {
            boost::json::object event;

            event["eventId"] = makeEventId();
            event["type"] = "chat.completed";
            event["username"] = username;
            event["sessionId"] = sessionId;

            ChatEventPublisher::publish(boost::json::serialize(event));
        } catch (const std::exception&) {
            // 本批采用尽力发布：
            // 聊天记录已保存，事件失败不改变聊天响应。
            std::clog<< "[chat-event] publish failed"<< std::endl;
        }
    }

    return response;
}

HttpResponse ChatHandler::history(const HttpRequest& request,const std::string& username){
    std::string sessionId;

    if(!readSessionId(request,sessionId)){
        return invalidBody();
    }

    std::lock_guard<std::mutex> lock(stateMutex_);
    const auto* session = sessions_.find(sessionId,username);

    if(!session){
        return missingSession();
    }
    
    boost::json::array entries;

    for(const auto& item:session->messages){
        boost::json::object entry;

        entry["role"] = item.role;
        entry["content"] = item.content;

        entries.push_back(entry);
    }

    boost::json::object result;

    result["sessionId"]=sessionId;
    result["messages"]=entries;
    result["title"] = session->title.empty() ? newChatTitle : session->title;

    return HttpResponse(
        200,
        "OK",
        boost::json::serialize(result)
    );
}

HttpResponse ChatHandler::remove(const HttpRequest& request, const std::string& username) {
    std::string sessionId;
    if (!readSessionId(request, sessionId)) return invalidBody();
    if (sessionId.size() > 20 || sessionId.front() == '0' ||
        sessionId.find_first_not_of("0123456789") != std::string::npos) return missingSession();
    const auto sessionGuard = sessionMutex(sessionId);
    std::lock_guard<std::mutex> serial(*sessionGuard);
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!sessions_.remove(sessionId, username)) return missingSession();
    return HttpResponse(200, "OK", R"({"success":true})");
}

HttpResponse ChatHandler::clear(const HttpRequest& request,const std::string& username) {

     std::string sessionId;

    if (!readSessionId(request, sessionId)) {
        return invalidBody();
    }

    if (sessionId.size() > 20 || sessionId.front() == '0' ||
        sessionId.find_first_not_of("0123456789") != std::string::npos) return missingSession();
    const auto sessionGuard = sessionMutex(sessionId);
    std::unique_lock<std::mutex> serial(*sessionGuard);
    std::lock_guard<std::mutex> lock(stateMutex_);
    auto* session = sessions_.find(sessionId,username);
    if (!session) return missingSession();

    if (!sessions_.save(sessionId, username, {})) {
        return missingSession();
    }

    return HttpResponse(
        200,
        "OK",
        R"({"success":true})"
    );
}
