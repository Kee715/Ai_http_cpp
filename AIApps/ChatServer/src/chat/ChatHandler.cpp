#include "chat/ChatHandler.h"
#include "chat/ChatService.h"
#include "model/ModelHttpClient.h"
#include "model/UserModelConfig.h"

#include <boost/json.hpp>
#include <charconv>
#include <cstdint>
#include <utility>

#include <exception>
#include <string>

namespace {
// 会话 ID 是无前导零的正整数，与数据库的 BIGINT UNSIGNED 对应。
//字符串转整数
bool validSessionId(const std::string& id) {
    if (id.empty() || id.front() == '0') return false;
    std::uint64_t number;
    const auto end = id.data() + id.size();
    const auto parsed = std::from_chars(id.data(), end, number);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

//将json中的键名为name的值赋值给result
bool stringField(
    const boost::json::object& object,const char* name,std::string& result){
    const auto* value = object.if_contains(name);

    if(!value||!value->is_string()||value->as_string().empty()){
        return false;
    }

    const auto& text = value->as_string();
    result.assign(text.c_str(),text.size());

    return true;
}
//返回400响应
HttpResponse invalidBody(){
    return HttpResponse(
        400,
        "Bad Request",
        R"({"error":"invalid request body"})"
    );
}
//返回404响应
HttpResponse missingSession() {
    return HttpResponse(
        404,
        "Not Found",
        R"({"error":"session not found"})"
    );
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
//将用户的模型配置信息封装成 HTTP 响应，返回给前端。
HttpResponse customModelResponse(const UserModelConfig& config, bool configured) {
    return privateResponse({{"configured", configured}, {"baseUrl", config.baseUrl}, {"model", config.model},
                          {"hasKey", configured}, {"protocol", protocolName(config.protocol)}});
}
}//namespace

HttpResponse ChatHandler::getModelSettings(const HttpRequest&,const std::string& username) {
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        UserModelConfig config;
        const bool configured = UserModelConfig::load(username, config);
        return privateResponse({{"mode", configured ? "custom" : "mock"},{"source", configured ? "user" : "default"}, {"model", config.model}});
    } catch (const std::exception&) {
        return HttpResponse(503, "Service Unavailable", R"({"error":"model config unavailable"})");
    }
}

HttpResponse ChatHandler::getCustomModel(const HttpRequest&, const std::string& username) {
    try {
        std::lock_guard<std::mutex> lock(stateMutex_);
        UserModelConfig config;
        const bool found = UserModelConfig::load(username, config);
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
        const auto config = UserModelConfig::save(username, data.as_object());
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
        config = UserModelConfig::fromInput(username, data.as_object(), ModelOperation::ListModels);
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
        UserModelConfig::remove(username);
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

        return HttpResponse(200,"OK",boost::json::serialize(result));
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
        sessions = sessions_.list(username, *query);//查询数据库
    }
    const bool more = sessions.size() > query->page.limit;
    if (more) sessions.pop_back();
    boost::json::array entries;
    for (const auto& session : sessions)
        entries.emplace_back(boost::json::object{{"id", session.id}, {"title", session.title}});
    return privateResponse({{"sessions", std::move(entries)}, {"hasMore", more}});
}
//查询历史聊天记录
HttpResponse ChatHandler::history(const HttpRequest& request, const std::string& username) {
    const auto& id = request.pathParams().at("sessionId");
    const auto query = HistoryQuery::parse(request);
    if (!query) return invalidQuery();
    if (!validSessionId(id)) return missingSession();

    const auto page = sessions_.historyPage(id, username, *query);
    if (!page) return missingSession();
    boost::json::array entries;
    for (const auto& item : page->messages) {
        entries.emplace_back(boost::json::object{{"role", item.role}, {"content", item.content}});
    }
    const auto title = page->title.empty() ? newChatTitle : page->title;
    return privateResponse({{"sessionId", id}, {"title", title}, {"messages", std::move(entries)},
                            {"firstId", page->firstId}, {"lastId", page->lastId},
                            {"reset", page->reset}, {"hasMore", page->hasMore}});
}
//删除用户的会话及其全部聊天记录
HttpResponse ChatHandler::remove(const HttpRequest& request, const std::string& username) {
    const auto& id = request.pathParams().at("sessionId");
    if (!validSessionId(id)) return missingSession();

    std::lock_guard<std::mutex> lock(stateMutex_);
    if (generations_.active(username + "/" + id))//username/session  ai生成任务队列中是否存在？
        return HttpResponse(409, "Conflict", R"({"error":"session is generating"})");

    if (!sessions_.remove(id, username)) return missingSession();//删除会话+删除聊天记录 两个数据库表
    return HttpResponse(200, "OK", R"({"success":true})");
}
//后台生成标题
void ChatHandler::scheduleTitle(const std::string& sessionId, const std::string& username,const UserModelConfig& config) {
    const auto key = "title:" + username + "/" + sessionId;
    if (background_.active(key)) return;
    auto task = [this, sessionId, username, config]() -> boost::asio::awaitable<void> {
        const auto prompt = sessions_.titleSource(sessionId, username);
        if (!prompt) co_return;
        auto title = co_await ContextSummaries::generateTitle(config, *prompt);
        if (!title.empty()) sessions_.saveTitle(sessionId, username, title);
    };
    background_.submit(key, std::move(task), [](bool) {});
}
//接受用户的聊天请求，构造流式响应，安排任务进队列
HttpResponse ChatHandler::stream(const HttpRequest& request, const std::string& username) {
    boost::system::error_code ec;
    const auto data = boost::json::parse(request.body(), ec);
    std::string sessionId, text;
    if (ec || !data.is_object() ||
        !stringField(data.as_object(), "sessionId", sessionId) ||
        !stringField(data.as_object(), "question", text)) return invalidBody();

    HttpResponse response(200, "OK", "");
    response.setContentType("application/x-ndjson; charset=utf-8");
    response.addHeader("Cache-Control", "no-store");
    response.addHeader("X-Accel-Buffering", "no");
    response.setStream([this, sessionId, text, username](auto write, auto finish) {
        if (!validSessionId(sessionId)) {
            write(R"({"type":"error","status":404,"error":"session not found"})" "\n");
            finish(true);
            return;
        }
        auto generate = [this, job = Generation{sessionId, text, username, write}]() -> boost::asio::awaitable<void> {
            try {
                co_await sendReply(job);
            } catch (const ChatStorageError&) {
                job.write(R"({"type":"error","status":503,"error":"chat storage unavailable"})" "\n");
            } catch (const std::exception&) {
                job.write(R"({"type":"error","status":500,"error":"request failed"})" "\n");
            }
        };
        if (!generations_.submit(username + "/" + sessionId, std::move(generate), finish)) {
            write(R"({"type":"error","status":503,"error":"generation queue full"})" "\n");
            finish(true);
        }
    });
    return response;
}

//处理后的前端的请求来进行llm回复
boost::asio::awaitable<void> ChatHandler::sendReply(const Generation& job) {
    const auto& sessionId = job.sessionId;
    const auto& username = job.username;
    const auto& text = job.text;
    const auto& write = job.write;

    const auto emit = [&](const boost::json::object& event) {
        write(boost::json::serialize(event) + "\n");
    };
    const auto fail = [&](int status, const char* message) {
        emit({{"type", "error"}, {"status", status}, {"error", message}});
    };
    //流式输出回调的具体实现
    const auto onText = [&](const std::string& delta) {
        emit({{"type", "delta"}, {"text", delta}});
    };
    std::optional<ChatSession> session;
    std::optional<ChatService> service;
    try {
        // 取出本次请求的历史后释放锁，不持锁等待模型。
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (text != "/time") service.emplace(username);
        const bool useSummary = service && service->model() && ContextSummaries::enabled();//判断本次是否允许使用历史摘要。
        session = sessions_.loadContext(sessionId, username, useSummary);//从数据库中加载当前会话的上下文。
    } catch (const AIConfigError& error) {
        fail(503, error.what());
        co_return;
    }
    if (!session) { fail(404, "session not found"); co_return; }
    session->messages.push_back({"user", text});
    const auto& title = session->title;
    if (!title.empty()) emit({{"type", "delta"}, {"text", ""}, {"title", title}});//输出标题

    std::string answer;
    if (!service) {
        try {
            answer = "当前服务时间： " + tools_.invoke("get_time", {});
            onText(answer);
        } catch (const std::exception&) {
            fail(503, "tool unavailable");
            co_return;
        }
    } else {
        try {
            answer = co_await service->ask(*session, tools_, onText);
        } catch (const AIRequestError&) {
            fail(502, "AI request failed");
            co_return;
        }
    }

    // 本轮问答写入成功后，才向客户端发送 done。
    if (!sessions_.appendTurn(sessionId, username, text, answer)) {
        fail(404, "session not found");
        co_return;
    }

    boost::json::object done{{"type", "done"}, {"sessionId", sessionId}, {"answer", answer}};
    if (!title.empty()) done["title"] = title;
    emit(done);

    if (service && service->model()) {
        try {
            summaries_.schedule(*session, *service->model());
            if (title.empty()) scheduleTitle(sessionId, username, *service->model());
        } catch (const std::exception&) {
            // 本轮问答已经保存。调度失败时等下一轮重试。
        }
    }
}
