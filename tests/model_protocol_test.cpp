#include <boost/json.hpp>
#include "model/ModelProtocol.h"
#include "model/ModelStream.h"
#include "model/UserModelConfig.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
template <typename Action>
void rejects(Action action, const std::string& message) {
    bool rejected = false;
    try { action(); } catch (const std::exception&) { rejected = true; }
    require(rejected, message);
}
}

int main() {
    namespace json = boost::json;
    try {
        const auto openai = ModelProtocol::OpenAIChatCompletions;
        const auto anthropic = ModelProtocol::AnthropicMessages;
        std::string streamed;
        ModelStream openAIStream(openai, [&](const std::string& text) { streamed += text; });
        openAIStream.append("data: {\"choices\":[{\"delta\":{\"content\":\"# 标题\"}}]}\r\n");
        require(streamed.empty(), "an incomplete SSE event was emitted");
        openAIStream.append("\r\n");
        require(streamed == "# 标题", "OpenAI did not emit the first delta immediately");
        openAIStream.append("data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n");
        require(openAIStream.finish().at("content") == "# 标题", "OpenAI final text differs from its delta");

        ModelStream toolStream(openai, {});
        toolStream.append("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call1\",\"type\":\"function\",\"function\":{\"name\":\"get_time\",\"arguments\":\"{\"}}]}}]}\n\n");
        toolStream.append("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n");
        const auto toolResult = toolStream.finish();
        require(toolResult.at("tool_calls").as_array().front().as_object().at("function").as_object().at("arguments") == "{}",
                "OpenAI tool arguments were not reassembled");

        streamed.clear();
        ModelStream anthropicStream(anthropic, [&](const std::string& text) { streamed += text; });
        anthropicStream.append("event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n");
        anthropicStream.append("data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"**bold**\"}}\n\n");
        require(streamed == "**bold**", "Anthropic did not emit the first delta immediately");
        rejects([&] { anthropicStream.finish(); }, "a truncated Anthropic stream was accepted");
        anthropicStream.append("data: {\"type\":\"content_block_stop\",\"index\":0}\n\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}\n\ndata: {\"type\":\"message_stop\"}\n\n");
        require(anthropicStream.finish().at("content") == "**bold**", "Anthropic final text differs from its delta");
        const json::object function{{"name", "get_time"}, {"description", "time"},
            {"parameters", json::object{{"type", "object"}, {"properties", json::object{}}}}};
        json::object request{{"model", "test-model"}, {"stream", false},
            {"messages", json::array{
                json::object{{"role", "system"}, {"content", "instructions"}},
                json::object{{"role", "user"}, {"content", "time?"}}}},
            {"tools", json::array{json::object{{"type", "function"}, {"function", function}}}},
            {"tool_choice", "auto"}};
        require(encodeModelRequest(openai, request) == request, "OpenAI payload changed");
        const auto encoded = encodeModelRequest(anthropic, request);
        require(encoded.at("messages").as_array().size() == 1, "system must be separated");
        require(encoded.at("system").as_array().front().as_object().at("text") == "instructions", "system lost");
        require(encoded.at("max_tokens").as_int64() > 0, "Anthropic token budget missing");
        require(encoded.at("tools").as_array().front().as_object().at("input_schema") == function.at("parameters"), "tool schema changed");
        json::array blocks{
            json::object{{"type", "thinking"}, {"thinking", "reasoning"}, {"signature", "signature"}},
            json::object{{"type", "tool_use"}, {"id", "call1"}, {"name", "get_time"}, {"input", json::object{}}},
            json::object{{"type", "tool_use"}, {"id", "call2"}, {"name", "get_time"}, {"input", json::object{}}}};
        const auto decoded = decodeModelResponse(anthropic, json::object{{"role", "assistant"},
            {"content", blocks}, {"stop_reason", "tool_use"}});
        require(decoded.at("tool_calls").as_array().size() == 2, "parallel tools lost");
        require(decoded.at("tool_calls").as_array().front().as_object().at("function").as_object().at("arguments") == "{}", "tool arguments not serialized");
        auto& messages = request.at("messages").as_array();
        messages.push_back(decoded);
        messages.push_back(json::object{{"role", "tool"}, {"tool_call_id", "call1"}, {"content", "time1"}});
        messages.push_back(json::object{{"role", "tool"}, {"tool_call_id", "call2"}, {"content", "failed"}, {"is_error", true}});
        request["tool_choice"] = "none";
        const auto followup = encodeModelRequest(anthropic, request);
        const auto& outgoing = followup.at("messages").as_array();
        require(outgoing.size() == 3, "tool results must share a user message");
        require(outgoing.at(1).as_object().at("content") == blocks, "signed thinking blocks not preserved");
        const auto& results = outgoing.back().as_object().at("content").as_array();
        require(results.size() == 2 && results.back().as_object().at("is_error").as_bool(), "tool error result missing");
        require(followup.at("tool_choice").as_object().at("type") == "none", "tool limit not encoded");
        const auto answer = decodeModelResponse(anthropic, json::object{{"role", "assistant"},
            {"content", json::array{json::object{{"type", "text"}, {"text", "hello "}},
                                   json::object{{"type", "text"}, {"text", "world"}}}}, {"stop_reason", "end_turn"}});
        require(answer.at("content") == "hello world", "text blocks lost");
        rejects([&] { decodeModelResponse(anthropic, json::object{{"role", "assistant"},
            {"content", blocks}, {"stop_reason", "max_tokens"}}); }, "truncated reply accepted");
        rejects([&] { decodeModelResponse(openai, json::object{{"choices", json::array{}}}); }, "empty choices accepted");
        rejects([&] { parseProtocol("guess-from-url"); }, "unknown protocol accepted");
        const auto endpoint = [](const std::string& base, ModelProtocol protocol, ModelOperation operation) {
            return UserModelConfigStore::validateEndpoint(base, false, protocol, operation).url;
        };
        require(endpoint("https://api.example.com/proxy/v1/chat/completions", openai, ModelOperation::ListModels)
            == "https://api.example.com/proxy/v1/models", "OpenAI prefix lost");
        require(endpoint("https://api.example.com/v1/", anthropic, ModelOperation::Chat)
            == "https://api.example.com/v1/messages", "Anthropic base path wrong");
        require(endpoint("https://api.example.com", anthropic, ModelOperation::ListModels)
            == "https://api.example.com/v1/models", "Anthropic root path wrong");
        require(endpoint("https://api.example.com/v1/messages", anthropic, ModelOperation::ListModels)
            == "https://api.example.com/v1/models", "Anthropic suffix duplicated");
        for (const auto& url : {"http://api.example.com", "https://127.0.0.1", "https://192.168.1.2",
                                "https://localhost", "https://user:pass@api.example.com", "https://api.example.com?target=private"}) {
            rejects([&] { endpoint(url, openai, ModelOperation::ListModels); }, "unsafe model-list URL accepted");
        }
        const UserModelConfig stored{"https://api.example.com/v1", "test-model", "unit-test-secret", anthropic};
        UserModelConfigStore::save("protocoltest", stored);
        UserModelConfig loaded;
        require(UserModelConfigStore::load("protocoltest", loaded), "saved config missing");
        require(loaded.protocol == anthropic && loaded.apiKey == stored.apiKey && loaded.baseUrl == stored.baseUrl,
                "protocol config round-trip failed");
        UserModelConfigStore::remove("protocoltest");
        std::cout << "Protocol mapping, tool round-trip, endpoint validation and encrypted config: PASS\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
