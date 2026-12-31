#include "tools/McpWebSearch.h"

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

namespace json = boost::json;

struct Response {
    std::string body;
    std::string session;
};

std::size_t writeBody(char* data, std::size_t size, std::size_t count, void* ptr) {
    const auto bytes = size * count;
    try {
        static_cast<Response*>(ptr)->body.append(data, bytes);
    } catch (...) {
        return 0;
    }
    return bytes;
}
//每次接受一行数据，请求头的数据，只需要找到"mcp-session-id"
std::size_t readHeader(char* data, std::size_t size, std::size_t count, void* ptr) {
    const auto bytes = size * count;
    try {
        std::string line(data, bytes);
        const auto colon = line.find(':');
        if (colon == std::string::npos) return bytes;

        std::string name = line.substr(0, colon);
        std::transform(name.begin(), name.end(), name.begin(),[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        
        if (name == "mcp-session-id") {
            std::string value = line.substr(colon + 1);
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) value.erase(value.begin());
            while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) value.pop_back();
            if (!value.empty()) static_cast<Response*>(ptr)->session = std::move(value);
        }
        return bytes;
    } catch (...) {
        return 0;
    }
}
//解析 JSON 或 SSE 格式的响应
json::object parseReply(const std::string& body, int id) {
    //完整json处理
    auto match = [id](const std::string& text) -> json::object {
        boost::system::error_code ec;
        auto value = json::parse(text, ec);
        if (ec || !value.is_object()) return {};
        auto object = value.as_object();
        const auto* replyId = object.if_contains("id");
        if (!replyId || !replyId->is_int64() || replyId->as_int64() != id) return {};
        return object;
    };

    if (auto reply = match(body); !reply.empty()) return reply;
    //sse格式解析
    std::size_t start = 0;
    while (start < body.size()) {
        const auto end = body.find('\n', start);
        auto line = body.substr(start, end == std::string::npos ? end : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("data:", 0) == 0) {
            if (auto reply = match(line.substr(5)); !reply.empty()) return reply;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    throw std::runtime_error("invalid MCP response");
}

class McpClient {
public:
    McpClient(std::string url, std::string key) : url_(std::move(url)), key_(std::move(key)) {}

    json::object post(const json::object& request, int id, bool notification = false) {
        using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
        Curl curl(curl_easy_init(), &curl_easy_cleanup);

        struct Headers {
            curl_slist* list = nullptr;
            ~Headers() { curl_slist_free_all(list); }
            void add(const std::string& value) { list = curl_slist_append(list, value.c_str()); }
        } headers;

        headers.add("Content-Type: application/json");
        headers.add("Accept: application/json, text/event-stream");
        headers.add("Authorization: Bearer " + key_);
        if (!session_.empty()) headers.add("Mcp-Session-Id: " + session_);
        if (!version_.empty()) headers.add("MCP-Protocol-Version: " + version_);

        const std::string data = json::serialize(request);
        Response response;
        curl_easy_setopt(curl.get(), CURLOPT_URL, url_.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.list);
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, data.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(data.size()));
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeBody);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl.get(), CURLOPT_HEADERFUNCTION, readHeader);
        curl_easy_setopt(curl.get(), CURLOPT_HEADERDATA, &response);
        curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 8L);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 25L);
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);

        if (curl_easy_perform(curl.get()) != CURLE_OK) throw std::runtime_error("MCP request failed");
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        if (status < 200 || status >= 300) throw std::runtime_error("MCP HTTP error");

        if (!response.session.empty()) session_ = std::move(response.session);
        if (notification) return {};

        auto reply = parseReply(response.body, id);
        if (reply.if_contains("error")) throw std::runtime_error("MCP RPC error");
        return reply.at("result").as_object();
    }

    void initialize() {
        auto request = json::parse(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-03-26","capabilities":{},"clientInfo":{"name":"Ai_http_cpp","version":"1.0"}}})").as_object();
        auto result = post(request, 1);
        version_ = std::string(result.at("protocolVersion").as_string());

        auto notification = json::parse(R"({"jsonrpc":"2.0","method":"notifications/initialized"})").as_object();
        post(notification, 0, true);
    }

private:
    std::string url_;
    std::string key_;
    std::string session_;
    std::string version_;
};

}  // namespace

bool mcpSearchConfigured() {
    const char* url = std::getenv("MCP_SERVER_URL");
    const char* key = std::getenv("DASHSCOPE_API_KEY");
    return url && *url && key && *key;
}

std::string mcpWebSearch(const boost::json::object& args) {
    const json::object toolArgs{
        {"server_code", "WebSearch"},
        {"tool_name", "bailian_web_search"},
        {"params", json::object{
            {"query", args.at("query").as_string()},
            {"count", 3}
        }}
    };
    return mcpCallTool(toolArgs);
}
//调用指定的工具
std::string mcpDiscoverTools(const boost::json::object& args) {
    const std::string query(args.at("query").as_string());
    McpClient client(std::getenv("MCP_SERVER_URL"), std::getenv("DASHSCOPE_API_KEY"));
    client.initialize();

    auto request = json::parse(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"search_tool","arguments":{"query":"","topN":3}}})").as_object();
    request.at("params").as_object().at("arguments").as_object()["query"] = query;

    auto result = client.post(request, 2);
    if (const auto* isError = result.if_contains("isError"); isError && isError->is_bool() && isError->as_bool()) {
        throw std::runtime_error("MCP discovery failed");
    }

    json::array tools;
    for (const auto& block : result.at("content").as_array()) {
        const auto* text = block.as_object().if_contains("text");
        if (!text || !text->is_string()) continue;
        boost::system::error_code ec;
        auto decoded = json::parse(text->as_string(), ec);
        if (ec || !decoded.is_object()) continue;
        const auto* data = decoded.as_object().if_contains("search_data");
        if (!data || !data->is_array()) continue;
        for (const auto& item : data->as_array()) {
            const auto& candidate = item.as_object();
            json::object tool{
                {"server_code", candidate.at("server_code")},
                {"tool_name", candidate.at("tool_name")},
                {"tool_inputSchema", candidate.at("tool_inputSchema")},
            };
            if (const auto* desc = candidate.if_contains("tool_description"); desc && desc->is_string()) {
                tool["tool_description"] = *desc;
            }
            tools.push_back(std::move(tool));
            if (tools.size() == 3) break;
        }
        break;
    }
    return json::serialize(json::object{{"tools", std::move(tools)}});
}

std::string mcpCallTool(const boost::json::object& args) {
    McpClient client(std::getenv("MCP_SERVER_URL"), std::getenv("DASHSCOPE_API_KEY"));
    client.initialize();
    //构造请求模板
    auto request = json::parse(R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"call_tool","arguments":{}}})").as_object();
    request.at("params").as_object()["arguments"] = args;
    //执行并且返回结果
    auto result = client.post(request, 2);
    if (const auto* isError = result.if_contains("isError"); isError && isError->is_bool() && isError->as_bool()) {
        throw std::runtime_error("MCP tool failed");
    }
    return json::serialize(result);
}
