#include "chat/ChatHandler.h"
#include "chat/ChatService.h"
#include "model/ModelHttpClient.h"
#include "model/UserModelConfig.h"
#include "messaging/ChatEventPublisher.h"

#include <boost/json.hpp>
#include <openssl/rand.h>
#include <openssl/evp.h>
#include <algorithm>
#include <utility>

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

HttpResponse privateResponse(const boost::json::object& body) {
    HttpResponse response(200, "OK", boost::json::serialize(body));
    response.addHeader("Cache-Control", "no-store");
    return response;
}

HttpResponse invalidQuery() {
    return HttpResponse(400, "Bad Request", R"({"error":"invalid query parameters"})");
}

// 数据库整批替换历史时行号会改变。用消息序号和此前内容的摘要确认客户端的同步位置。
std::string historyCheckpoint(const std::vector<ChatMessage>& messages, std::size_t end) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("cannot initialize history digest");
    const auto add = [&](const std::string& text) {
        const auto length = std::to_string(text.size()) + ":";
        if (EVP_DigestUpdate(ctx.get(), length.data(), length.size()) != 1 ||
            EVP_DigestUpdate(ctx.get(), text.data(), text.size()) != 1)
            throw std::runtime_error("cannot update history digest");
    };
    for (std::size_t i = 0; i < end; ++i) {
        add(messages[i].role);
        add(messages[i].content);
    }
    unsigned char bytes[EVP_MAX_MD_SIZE];
    unsigned length;
    if (EVP_DigestFinal_ex(ctx.get(), bytes, &length) != 1)
        throw std::runtime_error("cannot finish history digest");
    std::string digest;
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < length; ++i) {
        digest += hex[bytes[i] >> 4];
        digest += hex[bytes[i] & 15];
    }
    return digest;
}

HttpResponse customModelResponse(const UserModelConfig& config, bool configured) {
    return privateResponse({{"configured", configured}, {"baseUrl", config.baseUrl}, {"model", config.model},
                          {"hasKey", configured}, {"protocol", protocolName(config.protocol)}});
}
}//namespace

HttpResponse ChatHandler::getModelSettings(
    const HttpRequest&,
    const std::string& username
) {
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        UserModelConfig config;
        const bool configured = UserModelConfigStore::load(username, config);
        return privateResponse({{"mode", configured ? "custom" : "mock"},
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

HttpResponse ChatHandler::listSessions(const HttpRequest& request, const std::string& username) {
    const auto query = SessionQuery::parse(request);
    if (!query) return invalidQuery();
    std::vector<ChatSessionSummary> sessions;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        sessions = sessions_.list(username, *query);
    }
    const bool more = sessions.size() > query->page.limit;
    if (more) sessions.pop_back();
    boost::json::array entries;
    for (const auto& session : sessions)
        entries.emplace_back(boost::json::object{{"id", session.id}, {"title", session.title}});
    return privateResponse({{"sessions", std::move(entries)}, {"hasMore", more}});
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

HttpResponse ChatHandler::stream(const HttpRequest& request, const std::string& username) {
    boost::system::error_code ec;
    const auto data = boost::json::parse(request.body(), ec);
    std::string sessionId, text;
    if (ec || !data.is_object() ||
        !stringField(data.as_object(), "sessionId", sessionId) ||
        !stringField(data.as_object(), "question", text)) return invalidBody();
    if (!ChatSessionManager::validId(sessionId)) return missingSession();

    HttpResponse response(200, "OK", "");
    response.setContentType("application/x-ndjson; charset=utf-8");
    response.addHeader("Cache-Control", "no-store");
    response.addHeader("X-Accel-Buffering", "no");
    response.setStream([this, sessionId, text, username](const HttpResponse::StreamWriter& write) {
        try {
            sendReply(sessionId, text, username, write);
        } catch (const ChatStorageError&) {
            write(R"({"type":"error","status":503,"error":"chat storage unavailable"})" "\n");
        } catch (const std::exception&) {
            write(R"({"type":"error","status":500,"error":"request failed"})" "\n");
        }
    });
    return response;
}

// 响应头已经发出，后续结果和错误都通过同一条 NDJSON 流发送。
void ChatHandler::sendReply(const std::string& sessionId, const std::string& text,
                            const std::string& username, const HttpResponse::StreamWriter& write) {
    const auto emit = [&](const boost::json::object& event) {
        write(boost::json::serialize(event) + "\n");
    };
    const auto fail = [&](int status, const char* message) {
        emit({{"type", "error"}, {"status", status}, {"error", message}});
    };
    const auto onText = [&](const std::string& delta) {
        emit({{"type", "delta"}, {"text", delta}});
    };
    const auto sessionGuard = sessionMutex(sessionId);
    std::lock_guard<std::mutex> serial(*sessionGuard);
    std::vector<ChatMessage> pending;
    std::optional<std::string> title;
    {
        // 复制历史后立即释放共享锁，不持锁等待模型。
        std::lock_guard<std::mutex> lock(stateMutex_);
        auto* session = sessions_.find(sessionId, username);
        if (!session) return fail(404, "session not found");
        title = sessions_.setInitialTitle(*session, text);
        if (!title) return fail(404, "session not found");
        pending = session->messages;
    }
    pending.push_back({"user", text});
    emit({{"type", "delta"}, {"text", ""}, {"title", *title}});

    std::string answer;
    if (text == "/time") {
        try {
            answer = "当前服务时间： " + tools_.invoke("get_time", {});
            onText(answer);
        } catch (const std::exception&) {
            return fail(503, "tool unavailable");
        }
    } else {
        try {
            const ChatService service = [&] {
                std::lock_guard<std::mutex> lock(stateMutex_);
                return ChatService(username);
            }();
            answer = service.ask(pending, tools_, onText);
        } catch (const AIConfigError& error) {
            return fail(503, error.what());
        } catch (const AIRequestError&) {
            return fail(502, "AI request failed");
        }
    }

    pending.push_back({"assistant", answer});
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (!sessions_.save(sessionId, username, pending)) return fail(404, "session not found");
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

    emit({{"type", "done"}, {"sessionId", sessionId}, {"answer", answer}, {"title", *title}});
}

HttpResponse ChatHandler::history(const HttpRequest& request, const std::string& username) {
    const auto& id = request.pathParams().at("sessionId");
    const auto query = HistoryQuery::parse(request);
    if (!query) return invalidQuery();

    std::unique_lock<std::mutex> lock(stateMutex_);
    const auto* session = sessions_.find(id, username);
    if (!session) return missingSession();
    const auto& messages = session->messages;
    const auto total = messages.size();
    const auto limit = query->page.limit;
    const auto after = query->afterId.value_or(0);
    bool reset = after > total;
    std::string checkpoint;
    if (!reset && !query->checkpoint.empty()) {
        checkpoint = historyCheckpoint(messages, after);
        reset = checkpoint != query->checkpoint;
    }

    // [begin, end) 始终按消息原顺序返回。第一页从最近的消息向前取。
    std::size_t begin, end;
    const bool incremental = query->afterId && !reset;
    if (incremental) {
        begin = after;
        end = begin + std::min(limit, total - begin);
    } else {
        end = query->beforeId ? std::min(total, *query->beforeId - 1)
                              : total - std::min(total, query->page.offset);
        begin = end - std::min(limit, end);
    }

    if (checkpoint.empty() || end != after || reset) checkpoint = historyCheckpoint(messages, end);
    boost::json::array entries;
    for (auto i = begin; i < end; ++i) {
        const auto& item = messages[i];
        entries.emplace_back(boost::json::object{{"role", item.role}, {"content", item.content}});
    }
    const auto title = session->title.empty() ? newChatTitle : session->title;
    lock.unlock();
    return privateResponse({{"sessionId", id}, {"title", title}, {"messages", std::move(entries)},
                            {"firstId", begin == end ? 0 : begin + 1}, {"lastId", end},
                            {"checkpoint", checkpoint}, {"reset", reset},
                            {"hasMore", incremental ? end < total : begin > 0}});
}

HttpResponse ChatHandler::remove(const HttpRequest& request, const std::string& username) {
    const auto& id = request.pathParams().at("sessionId");
    if (!ChatSessionManager::validId(id)) return missingSession();
    const auto guard = sessionMutex(id);
    std::lock_guard<std::mutex> serial(*guard);
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!sessions_.remove(id, username)) return missingSession();
    return HttpResponse(200, "OK", R"({"success":true})");
}

HttpResponse ChatHandler::clear(const HttpRequest& request, const std::string& username) {
    const auto& id = request.pathParams().at("sessionId");
    if (!ChatSessionManager::validId(id)) return missingSession();
    const auto guard = sessionMutex(id);
    std::lock_guard<std::mutex> serial(*guard);
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!sessions_.save(id, username, {})) return missingSession();
    return HttpResponse(200, "OK", R"({"success":true})");
}
