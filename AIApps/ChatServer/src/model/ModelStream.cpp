#include "model/ModelStream.h"

#include <stdexcept>
#include <utility>

namespace {
namespace json = boost::json;
//json转string
std::string stringValue(const json::value& value) {
    return std::string(value.as_string());
}
//将dalta的键值对保存在object
void appendField(json::object& object, const char* field, const json::object& delta) {
    const auto* value = delta.if_contains(field);
    if (!value || value->is_null()) return;
    if (!object.contains(field)) object[field] = "";//不存在键，则创造键名
    object.at(field).as_string().append(value->as_string());
}
}  // namespace

ModelStream::ModelStream(ModelProtocol protocol, const ModelTextSink& onText, std::string outputPrefix)
    : protocol_(protocol), onText_(onText), outputPrefix_(std::move(outputPrefix)) {}
//切行，追加data、
//接受一部分http响应来的正文
//确保数据是一整行再交给openai/anthropic解析
//只接受响应体
void ModelStream::append(std::string_view bytes) {
    buffer_.append(bytes);
    std::size_t start = 0;
    for (auto newline = buffer_.find('\n', start); newline != std::string::npos;newline = buffer_.find('\n', start)) {
        std::string_view line(buffer_.data() + start, newline - start);
        start = newline + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

        if (line.empty()) {//空行数据结束
            if (!data_.empty()) event();
        } else if (line.substr(0, 5) == "data:") {
            line.remove_prefix(5);
            if (!line.empty() && line.front() == ' ') line.remove_prefix(1);
            if (!data_.empty()) data_ += '\n';
            data_ += line;
        }
    }
    buffer_.erase(0, start);
}

void ModelStream::event() {
    if (protocol_ == ModelProtocol::OpenAIChatCompletions && data_ == "[DONE]") {
        stopped_ = true;
    } else {
        const auto message = json::parse(data_).as_object();
        if (message.contains("error")) throw std::runtime_error("provider stream error");
        if (!stopped_) {
            if (protocol_ == ModelProtocol::OpenAIChatCompletions) openAI(message);
            else anthropic(message);
        }
    }
    data_.clear();
}
// 只转发可见文字。纯工具调用轮次没有正文，也不会多发空行。
void ModelStream::emitText(const json::string& value) {
    if (!onText_ || value.empty()) return;
    if (!outputPrefix_.empty()) {
        onText_(outputPrefix_);
        outputPrefix_.clear();
    }
    onText_(std::string(value));
}
/*
 * OpenAI 流式响应示例（SSE）
 *
 * ① 开始响应
 * data: {"choices":[{"delta":{"role":"assistant","content":""},"finish_reason":null}]}
 *
 * ② 逐步输出文本
 * data: {"choices":[{"delta":{"content":"我来帮你"},"finish_reason":null}]}
 *
 * data: {"choices":[{"delta":{"content":"查询北京天气。"},"finish_reason":null}]}
 *
 * ③ 开始工具调用
 * data: {"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call_123","type":"function","function":{"name":"get_weather","arguments":""}}]},"finish_reason":null}]}
 *
 * ④ 分片传输工具参数
 * data: {"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"city\":"}}]},"finish_reason":null}]}
 *
 * data: {"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"\"Beijing\"}"}}]},"finish_reason":null}]}
 *
 * ⑤ 告知结束原因
 * data: {"choices":[{"delta":{},"finish_reason":"tool_calls"}]}
 *
 * ⑥ 整个响应结束
 * data: [DONE]
 *
 * 最终组装结果：
 * {
 *     "role": "assistant",
 *     "content": "我来帮你查询北京天气。",
 *     "tool_calls": [
 *         {
 *             "id": "call_123",
 *             "type": "function",
 *             "function": {
 *                 "name": "get_weather",
 *                 "arguments": "{\"city\":\"Beijing\"}"
 *             }
 *         }
 *     ]
 * }
 */
void ModelStream::openAI(const json::object& message) {
    const auto& choices = message.at("choices").as_array();
    if (choices.empty()) return;
    const auto& choice = choices.front().as_object();
    if (const auto* reason = choice.if_contains("finish_reason"); reason && !reason->is_null()) {
        stopReason_ = stringValue(*reason);
    }

    const auto* delta = choice.if_contains("delta");//表示还在追加
    if (!delta || delta->is_null()) return;
    const auto& fields = delta->as_object();

    if (const auto* content = fields.if_contains("content"); content && !content->is_null()) {
        const auto& text = content->as_string();
        openAIText_.append(text.data(), text.size());
        emitText(text);
    }
    //工具调用字段
    const auto* calls = fields.if_contains("tool_calls");
    if (!calls || calls->is_null()) return;
    for (const auto& fragment : calls->as_array()) {//遍历所有工具字段
        const auto& call = fragment.as_object();
        const auto index = call.at("index").to_number<std::size_t>();//根据openai的工具索引
        if (blocks_.size() <= index) blocks_.resize(index + 1);
        //工具调用追加在blocks中
        auto& saved = blocks_[index].content;//一个工具一个块
        appendField(saved, "id", call);
        if (const auto* type = call.if_contains("type"); type && !type->is_null()) saved["type"] = *type;
        if (const auto* function = call.if_contains("function"); function && !function->is_null()) {
            if (!saved.contains("function")) saved["function"] = json::object{};
            appendField(saved.at("function").as_object(), "name", function->as_object());
            appendField(saved.at("function").as_object(), "arguments", function->as_object());
        }
    }
}
/*
 * Anthropic 流式响应示例（SSE）
 *
 * ① 整个消息开始
 * event: message_start
 * data: {"type":"message_start","message":{"role":"assistant","content":[]}}
 *
 * ② 开始文本块（index = 0）
 * event: content_block_start
 * data: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}
 *
 * ③ 逐步输出文本
 * event: content_block_delta
 * data: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"我来帮你"}}
 *
 * event: content_block_delta
 * data: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"查询北京天气。"}}
 *
 * ④ 文本块结束
 * event: content_block_stop
 * data: {"type":"content_block_stop","index":0}
 *
 * ⑤ 开始工具调用块（index = 1）
 * event: content_block_start
 * data: {"type":"content_block_start","index":1,"content_block":{"type":"tool_use","id":"toolu_123","name":"get_weather","input":{}}}
 *
 * ⑥ 分片传输工具参数
 * event: content_block_delta
 * data: {"type":"content_block_delta","index":1,"delta":{"type":"input_json_delta","partial_json":"{\"city\":"}}
 *
 * event: content_block_delta
 * data: {"type":"content_block_delta","index":1,"delta":{"type":"input_json_delta","partial_json":"\"Beijing\"}"}}
 *
 * ⑦ 工具调用块结束
 * event: content_block_stop
 * data: {"type":"content_block_stop","index":1}
 *
 * ⑧ 告知结束原因
 * event: message_delta
 * data: {"type":"message_delta","delta":{"stop_reason":"tool_use"}}
 *
 * ⑨ 整个消息结束
 * event: message_stop
 * data: {"type":"message_stop"}
 *
 * 最终组装结果（协议转换前）：
 * {
 *     "role": "assistant",
 *     "content": [
 *         {
 *             "type": "text",
 *             "text": "我来帮你查询北京天气。"
 *         },
 *         {
 *             "type": "tool_use",
 *             "id": "toolu_123",
 *             "name": "get_weather",
 *             "input": {
 *                 "city": "Beijing"
 *             }
 *         }
 *     ],
 *     "stop_reason": "tool_use"
 * }
 */
void ModelStream::anthropic(const json::object& message) {
    const auto type = stringValue(message.at("type"));
    if (type == "message_delta") {
        const auto* reason = message.at("delta").as_object().if_contains("stop_reason");
        if (reason && !reason->is_null()) stopReason_ = stringValue(*reason);
    } else if (type == "message_stop") {
        stopped_ = true;
    } else if (type == "content_block_start") {
        blocks_.push_back({message.at("content_block").as_object(), {}, false});
        if (blocks_.back().content.at("type") == "text") {
            emitText(blocks_.back().content.at("text").as_string());
        }
    } else if (type == "content_block_delta" || type == "content_block_stop") {
        auto& block = blocks_.at(message.at("index").to_number<std::size_t>());
        if (type == "content_block_stop") {
            block.closed = true;
            return;
        }
        const auto& delta = message.at("delta").as_object();
        const auto kind = stringValue(delta.at("type"));
        if (kind == "text_delta" && block.content.at("type") == "text") {
            appendField(block.content, "text", delta);
            emitText(delta.at("text").as_string());
        } else if (kind == "input_json_delta" && block.content.at("type") == "tool_use") {
            block.input += stringValue(delta.at("partial_json"));
        } else if (block.content.at("type") == "thinking") {
            if (kind == "thinking_delta") appendField(block.content, "thinking", delta);
            if (kind == "signature_delta") appendField(block.content, "signature", delta);
        }
    }
}

json::object ModelStream::finish() const {
    // 有些 OpenAI 兼容服务只发 finish_reason。传输结束时不能交付半条消息。
    const bool finishedChoice = protocol_ == ModelProtocol::OpenAIChatCompletions &&
                                !stopReason_.empty() && buffer_.empty() && data_.empty();
    if (!stopped_ && !finishedChoice) throw std::runtime_error("incomplete model stream");

    json::array blocks;
    for (const auto& block : blocks_) {
        if (protocol_ == ModelProtocol::AnthropicMessages && !block.closed) {
            throw std::runtime_error("incomplete model content block");
        }
        auto& content = blocks.emplace_back(block.content).as_object();
        // 流式接收时只拼接工具参数，整轮结束后再解析。
        if (!block.input.empty()) content["input"] = json::parse(block.input).as_object();
    }

    if (protocol_ == ModelProtocol::AnthropicMessages) {
        return decodeAnthropicResponse({{"role", "assistant"}, {"content", blocks}, {"stop_reason", stopReason_}});
    }
    return {{"role", "assistant"}, {"content", openAIText_}, {"tool_calls", blocks}};
}
