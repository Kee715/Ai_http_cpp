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

        ModelStream noSink(openai, {});
        noSink.append("data: {\"choices\":[{\"delta\":{\"content\":\"完整正文\"},\"finish_reason\":\"stop\"}]}\n\n");
        require(noSink.finish().at("content") == "完整正文", "finish_reason without a text callback lost the answer");

        streamed.clear();
        ModelStream toolStream(openai, [&](const std::string& text) { streamed += text; }, "\n\n");
        toolStream.append("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call1\",\"type\":\"function\",\"function\":{\"name\":\"get_time\",\"arguments\":\"{\"}}]}}]}\n\n");
        rejects([&] { toolStream.finish(); }, "unfinished tool call was returned to the caller");
        toolStream.append("data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n\ndata: [DONE]\n\n");
        const auto toolResult = toolStream.finish();
        require(streamed.empty(), "tool-only round emitted a separator");
        require(toolResult.at("tool_calls").as_array().front().as_object().at("function").as_object().at("arguments") == "{}",
                "OpenAI tool arguments were not reassembled");

        streamed.clear();
        ModelStream anthropicStream(anthropic, [&](const std::string& text) { streamed += text; }, "\n\n");
        anthropicStream.append("event: content_block_start\ndata: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n");
        require(streamed.empty(), "empty text block emitted a separator");
        anthropicStream.append("data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"**bold**\"}}\n\n");
        require(streamed == "\n\n**bold**", "Anthropic did not emit the first delta immediately");
        anthropicStream.append("data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"!\"}}\n\n");
        rejects([&] { anthropicStream.finish(); }, "truncated Anthropic reply accepted");
        anthropicStream.append("data: {\"type\":\"content_block_stop\",\"index\":0}\n\ndata: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}\n\ndata: {\"type\":\"message_stop\"}\n\n");
        require(streamed == "\n\n**bold**!", "separator repeated within a round");
        require(anthropicStream.finish().at("content") == "**bold**!", "display prefix leaked into model content");

        ModelStream toolBlock(anthropic, {});
        toolBlock.append(R"(data: {"type":"content_block_start","index":0,"content_block":{"type":"tool_use","id":"t","name":"probe","input":{}}}

data: {"type":"content_block_delta","index":0,"delta":{"type":"input_json_delta","partial_json":"{\"n\":"}}

data: {"type":"content_block_delta","index":0,"delta":{"type":"input_json_delta","partial_json":"42}"}}

data: {"type":"content_block_stop","index":0}

)");
        rejects([&] { toolBlock.finish(); }, "closing a tool block prematurely finished the whole response");
        toolBlock.append("data: {\"type\":\"message_stop\"}\n\n");
        const auto toolMessage = toolBlock.finish();
        require(toolMessage.at("_anthropic_content").at(0).at("input").at("n") == 42 &&
                toolMessage.at("tool_calls").at(0).at("function").at("arguments") == R"({"n":42})",
                "Anthropic tool input was not preserved in both message formats");
        const json::object function{{"name", "get_time"}, {"description", "time"},
            {"parameters", json::object{{"type", "object"}, {"properties", json::object{}}}}};
        json::object request{{"model", "test-model"}, {"stream", true},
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
        const auto decoded = decodeAnthropicResponse(json::object{{"role", "assistant"},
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
        const auto answer = decodeAnthropicResponse(json::object{{"role", "assistant"},
            {"content", json::array{json::object{{"type", "text"}, {"text", "hello "}},
                                   json::object{{"type", "text"}, {"text", "world"}}}}, {"stop_reason", "end_turn"}});
        require(answer.at("content") == "hello world", "text blocks lost");
        rejects([&] { parseProtocol("guess-from-url"); }, "unknown protocol accepted");
        const auto endpoint = [](const std::string& base, ModelProtocol protocol, ModelOperation operation) {
            return UserModelConfig::buildEndpointUrl(base, protocol, operation);
        };
        require(endpoint("https://api.example.com/proxy/v1/", openai, ModelOperation::ListModels)
            == "https://api.example.com/proxy/v1/models", "OpenAI prefix lost");
        require(endpoint("https://api.example.com/v1/", anthropic, ModelOperation::Chat)
            == "https://api.example.com/v1/messages", "Anthropic base path wrong");
        require(endpoint("https://api.example.com", anthropic, ModelOperation::ListModels)
            == "https://api.example.com/v1/models?limit=1000", "Anthropic root path or limit wrong");
        require(endpoint("https://api.example.com/proxy/v1/?region=us", anthropic, ModelOperation::ListModels)
            == "https://api.example.com/proxy/v1/models?region=us&limit=1000", "Anthropic query lost");
        require(endpoint("https://api.example.com/v1", openai, ModelOperation::Chat)
            == "https://api.example.com/v1/chat/completions", "OpenAI chat path wrong");
        for (const auto* suffix : {"/chat/completions", "/messages", "/models/"}) {
            const auto full = std::string("https://api.example.com/v1") + suffix;
            rejects([&] { endpoint(full, openai, ModelOperation::Chat); }, "full chat URL accepted");
            rejects([&] { endpoint(full, anthropic, ModelOperation::ListModels); }, "full models URL accepted");
        }
        rejects([&] { endpoint("http://api.example.com", openai, ModelOperation::ListModels); }, "http URL accepted");

        json::object input{{"baseUrl", "https://api.example.com/v1"}, {"apiKey", "test-key"}};
        const auto list = UserModelConfig::fromInput("alice", input, ModelOperation::ListModels);
        require(list.model.empty() && list.protocol == openai && list.apiKey == "test-key",
                "listing models should not require a model or an explicit protocol");
        const auto invalidConfig = [](const json::object& fields) {
            try {
                UserModelConfig::fromInput("alice", fields, ModelOperation::Chat);
            } catch (const ModelConfigInputError&) {
                return true;
            }
            return false;
        };
        require(invalidConfig(input), "chat accepted a missing model");
        input["model"] = "example-model";
        input["protocol"] = "anthropic_messages";
        const auto chat = UserModelConfig::fromInput("alice", input, ModelOperation::Chat);
        require(chat.protocol == anthropic && chat.model == "example-model", "chat settings lost");
        for (const auto* field : {"baseUrl", "model", "apiKey", "protocol"}) {
            auto invalid = input;
            invalid[field] = 42;
            require(invalidConfig(invalid), std::string("non-string field accepted: ") + field);
        }
        input["protocol"] = "unknown";
        require(invalidConfig(input), "unknown protocol accepted in model settings");
        input.erase("protocol");
        input.erase("apiKey");
        require(invalidConfig(input), "missing apiKey must not trigger key reuse");
        std::cout << "Protocol mapping, tool round-trip and endpoint validation: PASS\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
