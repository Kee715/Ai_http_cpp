#include "model/ModelProtocol.h"

#include <stdexcept>

std::string protocolName(ModelProtocol protocol) {
    switch (protocol) {
        case ModelProtocol::OpenAIChatCompletions:
            return "openai_chat_completions";
        case ModelProtocol::AnthropicMessages:
            return "anthropic_messages";
    }
    throw std::invalid_argument("invalid model protocol");
}

ModelProtocol parseProtocol(const std::string& name) {
    if (name == "openai_chat_completions") return ModelProtocol::OpenAIChatCompletions;
    if (name == "anthropic_messages") return ModelProtocol::AnthropicMessages;
    throw std::invalid_argument("invalid model protocol");
}
// POST /v1/chat/completions HTTP/1.1
// Content-Type: application/json
// Authorization: Bearer YOUR_API_KEY
// {
//     "model": "example-model",
//     "stream": true,
//     "messages": [
//         {
//             "role": "system",
//             "content": "你是一名 C++ 老师"
//         },
//         {
//             "role": "user",
//             "content": "什么是智能指针？"
//         }
//     ]
// }

// POST /v1/messages HTTP/1.1
// Content-Type: application/json
// x-api-key: YOUR_API_KEY
// anthropic-version: 2023-06-01
// {
//     "model": "example-model",
//     "max_tokens": 4096,
//     "stream": true,
//     "system": [
//         {
//             "type": "text",
//             "text": "你是一名 C++ 老师"
//         }
//     ],
//     "messages": [
//         {
//             "role": "user",
//             "content": "什么是智能指针？"
//         }
//     ]
// }
boost::json::object encodeModelRequest(ModelProtocol protocol, const boost::json::object& request) {
    namespace json = boost::json;
    if (protocol == ModelProtocol::OpenAIChatCompletions) return request;

    json::object encoded{
        {"model", request.at("model")},
        {"max_tokens", 4096},
        {"stream", request.at("stream")},
    };

    if (const auto* limit = request.if_contains("max_tokens")) encoded["max_tokens"] = *limit;
    json::array messages;
    json::array system;
    for (const auto& value : request.at("messages").as_array()) {
        const auto& message = value.as_object();
        const auto role = std::string(message.at("role").as_string());
        if (role == "system") {
            system.push_back(json::object{{"type", "text"}, {"text", message.at("content")}});
        } else if (role == "tool") {
            json::object result{
                {"type", "tool_result"},
                {"tool_use_id", message.at("tool_call_id")},
                {"content", message.at("content")},
            };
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

    if (!request.contains("tools")) return encoded;
    if (const auto* toolsValue = request.if_contains("tools"); toolsValue && toolsValue->is_array()) {
        json::array tools;
        for (const auto& value : toolsValue->as_array()) {
            const auto& function = value.as_object().at("function").as_object();
            tools.push_back(json::object{
                {"name", function.at("name")},
                {"description", function.at("description")},
                {"input_schema", function.at("parameters")},
            });
        }
        if (!tools.empty()) {
            encoded["tools"] = std::move(tools);
            if (const auto* choice = request.if_contains("tool_choice")) {
                encoded["tool_choice"] = json::object{{"type", *choice}};
            }
        }
    }
    return encoded;
}
// OpenAI 非流式响应示例，仅供对照。项目中的 OpenAI 流式消息由 ModelStream 直接组装。
// {
//     "id": "chatcmpl-123",
//     "model": "example-model",
//     "choices": [
//         {
//             "index": 0,
//             "message": {
//                 "role": "assistant",
//                 "content": "智能指针用于自动管理内存。"
//             },
//             "finish_reason": "stop"
//         }
//     ]
// }

// {
//     "id": "msg_123",
//     "type": "message",
//     "role": "assistant",
//     "model": "example-model",
//     "content": [
//         {
//             "type": "text",
//             "text": "智能指针用于自动管理内存。"
//         }
//     ],
//     "stop_reason": "end_turn"
// }
boost::json::object decodeAnthropicResponse(const boost::json::object& response) {
    namespace json = boost::json;
    const auto& content = response.at("content").as_array();
    std::string text;
    json::array calls;
    for (const auto& value : content) {
        const auto& block = value.as_object();
        const auto type = std::string(block.at("type").as_string());
        if (type == "text") {
            text += std::string(block.at("text").as_string());
        } else if (type == "tool_use") {
            calls.push_back(json::object{
                {"id", block.at("id")},
                {"type", "function"},
                {"function", json::object{
                    {"name", block.at("name")},
                    {"arguments", json::serialize(block.at("input"))},
                }},
            });
        }
    }
    return json::object{
        {"role", "assistant"},
        {"content", text},
        {"tool_calls", std::move(calls)},
        {"_anthropic_content", content},
    };
}
