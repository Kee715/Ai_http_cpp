#include "model/ModelHttpClient.h"

#include <curl/curl.h>
#include <memory>
#include <set>

namespace {
constexpr std::size_t maxResponseBytes = 1024 * 1024;

struct ResponseBody {
    CURL* curl;
    ModelStream* stream;
    std::string buffered;
    std::size_t bytes = 0;
    bool eventStream = false;
};

std::size_t writeBody(char* data, std::size_t size, std::size_t count, void* userData) {
    auto& output = *static_cast<ResponseBody*>(userData);
    if (size && count > maxResponseBytes / size) return 0;
    const std::size_t bytes = size * count;
    if (output.bytes > maxResponseBytes - bytes) return 0;
    if (output.stream && !output.bytes) {
        long status = 0;
        char* contentType = nullptr;
        curl_easy_getinfo(output.curl, CURLINFO_RESPONSE_CODE, &status);
        curl_easy_getinfo(output.curl, CURLINFO_CONTENT_TYPE, &contentType);
        output.eventStream = status >= 200 && status < 300 && contentType &&
            std::string_view(contentType).substr(0, 17) == "text/event-stream";
    }
    output.bytes += bytes;
    try {
        if (output.eventStream) output.stream->append(std::string_view(data, bytes));
        else output.buffered.append(data, bytes);
    } catch (...) { return 0; }
    return bytes;
}

class Headers {
public:
    ~Headers() { curl_slist_free_all(list_); }
    void add(const std::string& value) {
        auto* next = curl_slist_append(list_, value.c_str());
        if (!next) throw std::runtime_error("cannot allocate model headers");
        list_ = next;
    }
    curl_slist* get() const { return list_; }
private:
    curl_slist* list_ = nullptr;
};
boost::json::object performModelRequest(const UserModelConfig& config, ModelOperation operation,
    const boost::json::object* payload, const std::string& cursor, ModelStream* stream, bool& usedStream) {
    if (config.apiKey.empty() || config.apiKey.size() > 2048 ||
        config.apiKey.find_first_of("\r\n") != std::string::npos || config.apiKey.find('\0') != std::string::npos)
        throw std::invalid_argument("invalid API key");
    using CurlPtr = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    CurlPtr curl(curl_easy_init(), &curl_easy_cleanup);
    if (!curl) throw std::runtime_error("curl initialization failed");
    auto endpoint = UserModelConfigStore::validateEndpoint(config.baseUrl, true, config.protocol, operation);
    Headers headers;
    headers.add("Content-Type: application/json");
    switch (config.protocol) {
    case ModelProtocol::OpenAIChatCompletions:
        headers.add("Authorization: Bearer " + config.apiKey);
        break;
    case ModelProtocol::AnthropicMessages:
        headers.add("x-api-key: " + config.apiKey);
        headers.add("anthropic-version: 2023-06-01");
        break;
    }
    Headers resolved;
    resolved.add(endpoint.pinnedAddress);
    curl_easy_setopt(curl.get(), CURLOPT_RESOLVE, resolved.get());
    curl_easy_setopt(curl.get(), CURLOPT_PROXY, "");
    if (operation == ModelOperation::ListModels && config.protocol == ModelProtocol::AnthropicMessages) {
        endpoint.url += "?limit=1000";
        if (!cursor.empty()) {
            char* escaped = curl_easy_escape(curl.get(), cursor.c_str(), static_cast<int>(cursor.size()));
            if (!escaped) throw std::runtime_error("cannot encode model cursor");
            endpoint.url += "&after_id=" + std::string(escaped);
            curl_free(escaped);
        }
    }
    ResponseBody responseBody{curl.get(), stream, {}};
    const std::string requestBody = payload ? boost::json::serialize(*payload) : std::string{};
    curl_easy_setopt(curl.get(), CURLOPT_URL, endpoint.url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    if (payload) {
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, requestBody.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(requestBody.size()));
    }
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeBody);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &responseBody);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, operation == ModelOperation::ListModels ? 12L : 45L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    if (curl_easy_perform(curl.get()) != CURLE_OK) throw ModelHttpError(0, "model network request failed");
    long status = 0;
    if (curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status) != CURLE_OK || status < 200 || status >= 300)
        throw ModelHttpError(status, "model provider returned an error");
    usedStream = responseBody.eventStream;
    if (usedStream) return stream->finish();
    boost::system::error_code error;
    const auto response = boost::json::parse(responseBody.buffered, error);
    if (error || !response.is_object()) throw ModelHttpError(status, "invalid model response");
    return response.as_object();
}
}

boost::json::object requestModelJson(const UserModelConfig& config, ModelOperation operation,
    const boost::json::object* payload, const std::string& cursor) {
    bool usedStream = false;
    return performModelRequest(config, operation, payload, cursor, nullptr, usedStream);
}

boost::json::object streamModelMessage(const UserModelConfig& config,
    const boost::json::object& payload, const ModelTextSink& onText) {
    ModelStream stream(config.protocol, onText);
    bool usedStream = false;
    auto response = performModelRequest(config, ModelOperation::Chat, &payload, {}, &stream, usedStream);
    if (usedStream) return response;
    auto message = decodeModelResponse(config.protocol, response);
    const auto* content = message.if_contains("content");
    if (content && content->is_string() && !content->as_string().empty()) onText(std::string(content->as_string()));
    return message;
}

std::vector<ModelInfo> listAvailableModels(const UserModelConfig& config) {
    std::vector<ModelInfo> models;
    std::set<std::string> seen;
    std::set<std::string> cursors;
    std::string cursor;
    for (int page = 0; page < 5; ++page) {
        const auto response = requestModelJson(config, ModelOperation::ListModels, nullptr, cursor);
        const auto* data = response.if_contains("data");
        if (!data || !data->is_array()) throw std::runtime_error("invalid model list");
        for (const auto& value : data->as_array()) {
            if (!value.is_object()) throw std::runtime_error("invalid model entry");
            const auto* id = value.as_object().if_contains("id");
            if (!id || !id->is_string() || id->as_string().empty() || id->as_string().size() > 200)
                throw std::runtime_error("invalid model id");
            std::string name(id->as_string());
            const auto* display = value.as_object().if_contains("display_name");
            if (display && display->is_string() && !display->as_string().empty() && display->as_string().size() <= 200)
                name = std::string(display->as_string());
            if (seen.insert(std::string(id->as_string())).second)
                models.push_back({std::string(id->as_string()), name});
            if (models.size() > 5000) throw std::runtime_error("model list too large");
        }
        const auto* more = response.if_contains("has_more");
        if (config.protocol != ModelProtocol::AnthropicMessages || !more || (more->is_bool() && !more->as_bool()))
            return models;
        if (!more->is_bool()) throw std::runtime_error("invalid model pagination");
        const auto* last = response.if_contains("last_id");
        if (!last || !last->is_string() || last->as_string().empty() || last->as_string().size() > 200)
            throw std::runtime_error("invalid model cursor");
        cursor = std::string(last->as_string());
        if (!cursors.insert(cursor).second) throw std::runtime_error("repeated model cursor");
    }
    throw std::runtime_error("model list too large");
}
