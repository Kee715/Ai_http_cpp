#include "model/ModelProtocol.h"

#include <stdexcept>

namespace {
std::string textField(const boost::json::object& object, const char* name) {
    const auto* value = object.if_contains(name);
    if (!value || !value->is_string()) throw std::runtime_error("invalid model response");
    return std::string(value->as_string());
}
}

std::string protocolName(ModelProtocol protocol) {
    switch (protocol) {
    case ModelProtocol::OpenAIChatCompletions: return "openai_chat_completions";
    case ModelProtocol::AnthropicMessages: return "anthropic_messages";
    }
    throw std::invalid_argument("invalid model protocol");
}

ModelProtocol parseProtocol(const std::string& name) {
    if (name == "openai_chat_completions") return ModelProtocol::OpenAIChatCompletions;
    if (name == "anthropic_messages") return ModelProtocol::AnthropicMessages;
    throw std::invalid_argument("invalid model protocol");
}

boost::json::object encodeModelRequest(ModelProtocol protocol, const boost::json::object& request) {
    namespace json = boost::json;
    if (protocol == ModelProtocol::OpenAIChatCompletions) return request;
    json::object encoded{{"model", request.at("model")}, {"max_tokens", 4096}, {"stream", request.at("stream")}};
    json::array messages;
    json::array system;
    for (const auto& value : request.at("messages").as_array()) {
        const auto& message = value.as_object();
        const auto role = textField(message, "role");
        if (role == "system") {
            system.push_back(json::object{{"type", "text"}, {"text", message.at("content")}});
        } else if (role == "tool") {
            json::object result{{"type", "tool_result"}, {"tool_use_id", message.at("tool_call_id")},
                                {"content", message.at("content")}};
            if (const auto* failed = message.if_contains("is_error")) result["is_error"] = *failed;
            if (!messages.empty() && messages.back().as_object().at("role").as_string() == "user" &&
                messages.back().as_object().at("content").is_array()) {
                messages.back().as_object().at("content").as_array().push_back(std::move(result));
            } else {
                messages.push_back(json::object{{"role", "user"}, {"content", json::array{std::move(result)}}});
            }
        } else if (role == "assistant" && message.if_contains("_anthropic_content")) {
            messages.push_back(json::object{{"role", "assistant"}, {"content", message.at("_anthropic_content")}});
        } else {
            messages.push_back(json::object{{"role", role}, {"content", message.at("content")}});
        }
    }
    encoded["messages"] = std::move(messages);
    if (!system.empty()) encoded["system"] = std::move(system);
    json::array tools;
    for (const auto& value : request.at("tools").as_array()) {
        const auto& function = value.as_object().at("function").as_object();
        tools.push_back(json::object{{"name", function.at("name")}, {"description", function.at("description")},
                                    {"input_schema", function.at("parameters")}});
    }
    if (!tools.empty()) {
        encoded["tools"] = std::move(tools);
        encoded["tool_choice"] = json::object{{"type", request.at("tool_choice")}};
    }
    return encoded;
}

boost::json::object decodeModelResponse(ModelProtocol protocol, const boost::json::object& response) {
    namespace json = boost::json;
    if (protocol == ModelProtocol::OpenAIChatCompletions) {
        const auto* choices = response.if_contains("choices");
        if (!choices || !choices->is_array() || choices->as_array().empty() ||
            !choices->as_array().front().is_object()) throw std::runtime_error("invalid AI choices");
        const auto* message = choices->as_array().front().as_object().if_contains("message");
        if (!message || !message->is_object() || textField(message->as_object(), "role") != "assistant")
            throw std::runtime_error("invalid assistant message");
        return message->as_object();
    }
    if (textField(response, "role") != "assistant") throw std::runtime_error("invalid assistant message");
    const auto* content = response.if_contains("content");
    if (!content || !content->is_array()) throw std::runtime_error("invalid assistant content");
    const auto stop = textField(response, "stop_reason");
    if (stop != "end_turn" && stop != "stop_sequence" && stop != "tool_use")
        throw std::runtime_error("incomplete model response");
    std::string text;
    json::array calls;
    for (const auto& value : content->as_array()) {
        if (!value.is_object()) throw std::runtime_error("invalid content block");
        const auto& block = value.as_object();
        const auto type = textField(block, "type");
        if (type == "text") {
            text += textField(block, "text");
        } else if (type == "tool_use") {
            const auto* input = block.if_contains("input");
            if (!input || !input->is_object()) throw std::runtime_error("invalid tool input");
            calls.push_back(json::object{{"id", textField(block, "id")}, {"type", "function"},
                {"function", json::object{{"name", textField(block, "name")}, {"arguments", json::serialize(*input)}}}});
        } else if (type != "thinking" && type != "redacted_thinking") {
            throw std::runtime_error("unsupported content block");
        }
    }
    if ((stop == "tool_use") != !calls.empty()) throw std::runtime_error("invalid tool stop reason");
    return json::object{{"role", "assistant"}, {"content", text}, {"tool_calls", std::move(calls)},
                        {"_anthropic_content", *content}};
}
