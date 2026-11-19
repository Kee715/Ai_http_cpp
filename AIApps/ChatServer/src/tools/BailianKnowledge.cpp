#include "tools/BailianKnowledge.h"

#include <boost/json.hpp>
#include <curl/curl.h>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
namespace json = boost::json;
constexpr std::size_t maxResponseBytes = 2 * 1024 * 1024;

// 限制知识库响应大小，异常不跨越 libcurl 的 C 回调。
std::size_t writeBody(char* data, std::size_t size, std::size_t count, void* opaque) {
    if (size && count > maxResponseBytes / size) return 0;
    const auto bytes = size * count;
    auto& body = *static_cast<std::string*>(opaque);
    if (body.size() > maxResponseBytes - bytes) return 0;
    try { body.append(data, bytes); } catch (...) { return 0; }
    return bytes;
}

// 按字节限制文本，但不从 UTF-8 多字节字符中间截断。
std::string limitText(std::string text, std::size_t limit) {
    if (text.size() <= limit) return text;
    auto end = limit;
    while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
    text.resize(end);
    return text;
}

std::string getString(const json::object& object, const char* name) {
    const auto* value = object.if_contains(name);
    if (!value || !value->is_string()) return {};
    return std::string(value->as_string());
}

class Headers {
public:
    ~Headers() { curl_slist_free_all(list_); }
    void add(const std::string& value) {
        auto* next = curl_slist_append(list_, value.c_str());
        if (!next) throw std::runtime_error("knowledge headers unavailable");
        list_ = next;
    }
    curl_slist* get() const { return list_; }
private:
    curl_slist* list_ = nullptr;
};
} // namespace

bool knowledgeSearchConfigured() {
    const char* url = std::getenv("BAILIAN_RAG_URL");
    const char* index = std::getenv("BAILIAN_RAG_INDEX_ID");
    const char* key = std::getenv("DASHSCOPE_API_KEY");
    return url && *url && index && *index && key && *key;
}

// 用百炼索引检索文档，返回的片段用于辅助模型回答。
std::string knowledgeSearch(const boost::json::object& args) {
    const auto* value = args.if_contains("query");
    if (args.size() != 1 || !value || !value->is_string())
        throw std::invalid_argument("knowledge_search requires query");
    const std::string query(value->as_string().data(), value->as_string().size());
    if (query.empty() || query.size() > 1500 || query.find('\0') != std::string::npos)
        throw std::invalid_argument("invalid knowledge query");
    if (!knowledgeSearchConfigured()) throw std::runtime_error("knowledge search is not configured");
    const std::string url = std::getenv("BAILIAN_RAG_URL");
    const std::string key = std::getenv("DASHSCOPE_API_KEY");
    const std::string index = std::getenv("BAILIAN_RAG_INDEX_ID");
    if (url.rfind("https://", 0) != 0 || url.find_first_of("\r\n") != std::string::npos ||
        key.find_first_of("\r\n") != std::string::npos)
        throw std::invalid_argument("invalid knowledge configuration");

    using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    Curl curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) throw std::runtime_error("knowledge curl initialization failed");
    Headers headers;
    headers.add("Content-Type: application/json");
    headers.add("Authorization: Bearer " + key);
    json::object request{{"index_id", index}, {"query", query}, {"top_k", 5}};
    const auto data = json::serialize(request);
    std::string body;
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, data.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(data.size()));
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeBody);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_PROXY, "");
    if (curl_easy_perform(curl.get()) != CURLE_OK) throw std::runtime_error("knowledge request failed");
    long status = 0;
    if (curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || status < 200 || status >= 300)
        throw std::runtime_error("knowledge HTTP error");

    boost::system::error_code ec;
    const auto response = json::parse(body, ec);
    if (ec || !response.is_object()) throw std::runtime_error("invalid knowledge response");
    const auto& object = response.as_object();
    const auto* success = object.if_contains("success");
    const auto* result = object.if_contains("data");
    if (!success || !success->is_bool() || !success->as_bool() || !result || !result->is_object())
        throw std::runtime_error("knowledge retrieval failed");
    const auto* nodes = result->as_object().if_contains("nodes");
    if (!nodes || !nodes->is_array()) throw std::runtime_error("invalid knowledge nodes");
    json::array excerpts;
    for (const auto& node : nodes->as_array()) {
        if (!node.is_object()) continue;
        const auto& item = node.as_object();
        const auto* text = item.if_contains("text");
        if (!text || !text->is_string()) continue;
        std::string source = "阿里云知识库";
        if (const auto* meta = item.if_contains("metadata"); meta && meta->is_object()) {
            auto name = getString(meta->as_object(), "doc_name");
            if (name.empty()) name = getString(meta->as_object(), "title");
            if (!name.empty()) source = std::move(name);
        }
        excerpts.push_back(json::object{{"source", limitText(source, 600)},
                                        {"content", limitText(std::string(text->as_string()), 6000)}});
        if (excerpts.size() == 3) break;
    }
    // 空数组也如实交给模型，避免把无结果误说成检索成功命中。
    return json::serialize(json::object{{"results", std::move(excerpts)}});
}
