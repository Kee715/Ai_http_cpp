#include "tools/BailianKnowledge.h"

#include <boost/json.hpp>
#include <curl/curl.h>

#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

namespace json = boost::json;

std::size_t writeBody(char* data, std::size_t size, std::size_t count, void* opaque) {
    const auto bytes = size * count;
    try {
        static_cast<std::string*>(opaque)->append(data, bytes);
    } catch (...) {
        return 0;
    }
    return bytes;
}

std::string getString(const json::object& object, const char* name) {
    const auto* value = object.if_contains(name);
    return (value && value->is_string()) ? std::string(value->as_string()) : std::string{};
}

class Headers {
public:
    ~Headers() { curl_slist_free_all(list_); }
    void add(const std::string& value) { list_ = curl_slist_append(list_, value.c_str()); }
    curl_slist* get() const { return list_; }

private:
    curl_slist* list_ = nullptr;
};

}  // namespace

bool knowledgeSearchConfigured() {
    const char* url = std::getenv("BAILIAN_RAG_URL");
    const char* index = std::getenv("BAILIAN_RAG_INDEX_ID");//指定知识库id
    const char* key = std::getenv("DASHSCOPE_API_KEY");
    return url && *url && index && *index && key && *key;
}

std::string knowledgeSearch(const boost::json::object& args) {
    const std::string query(args.at("query").as_string());
    const std::string url = std::getenv("BAILIAN_RAG_URL");
    const std::string key = std::getenv("DASHSCOPE_API_KEY");
    const std::string index = std::getenv("BAILIAN_RAG_INDEX_ID");

    using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    Curl curl(curl_easy_init(), &curl_easy_cleanup);
    Headers headers;
    headers.add("Content-Type: application/json");
    headers.add("Authorization: Bearer " + key);

    const auto data = json::serialize(json::object{{"index_id", index}, {"query", query}, {"top_k", 5}});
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

    if (curl_easy_perform(curl.get()) != CURLE_OK) throw std::runtime_error("knowledge request failed");
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status < 200 || status >= 300) throw std::runtime_error("knowledge HTTP error");

    const auto response = json::parse(body).as_object();
    const auto& nodes = response.at("data").as_object().at("nodes").as_array();
    json::array excerpts;
    for (const auto& node : nodes) {
        const auto& item = node.as_object();
        const auto* text = item.if_contains("text");
        if (!text || !text->is_string()) continue;
        std::string source = "阿里云知识库";
        if (const auto* meta = item.if_contains("metadata"); meta && meta->is_object()) {
            auto name = getString(meta->as_object(), "doc_name");
            if (name.empty()) name = getString(meta->as_object(), "title");
            if (!name.empty()) source = std::move(name);
        }
        excerpts.push_back(json::object{{"source", source}, {"content", std::string(text->as_string())}});
        if (excerpts.size() == 3) break;
    }
    return json::serialize(json::object{{"results", std::move(excerpts)}});
}
// {
//     "data": {
//         "nodes": [
//             {
//                 "text": "协程是一种可以主动挂起和恢复的执行单元。",
//                 "score": 0.98,
//                 "metadata": {
//                     "doc_name": "C++并发编程.pdf"
//                 }
//             },
//             {
//                 "text": "多个协程可以运行在同一个线程上。",
//                 "score": 0.95,
//                 "metadata": {
//                     "title": "操作系统教程"
//                 }
//             },
//             {
//                 "text": "协程适用于大量异步IO操作的场景。",
//                 "score": 0.91
//             }
//         ]
//     }
// }
