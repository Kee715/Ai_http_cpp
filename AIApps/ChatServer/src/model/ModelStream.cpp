#include "model/ModelStream.h"

#include <stdexcept>

namespace {
namespace json = boost::json;

std::string stringValue(const json::value& value) {
    return std::string(value.as_string());
}

std::size_t indexOf(const json::object& object, std::size_t limit) {
    const auto index = object.at("index").to_number<std::size_t>();
    if (index >= limit) throw std::runtime_error("model stream index out of range");
    return index;
}

void appendField(json::object& object, const char* field, const json::object& delta) {
    const auto* value = delta.if_contains(field);
    if (!value || value->is_null()) return;
    if (!object.contains(field)) object[field] = "";
    object.at(field).as_string().append(value->as_string());
}
}

ModelStream::ModelStream(ModelProtocol protocol, const ModelTextSink& onText)
    : protocol_(protocol), onText_(onText) {}

void ModelStream::append(std::string_view bytes) {
    buffer_.append(bytes);
    std::size_t start = 0;
    for (auto newline = buffer_.find('\n', start); newline != std::string::npos;
         newline = buffer_.find('\n', start)) {
        std::string_view line(buffer_.data() + start, newline - start);
        start = newline + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) {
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

void ModelStream::text(const std::string& value) {
    if (value.empty()) return;
    content_ += value;
    if (onText_) onText_(value);
}

void ModelStream::openAI(const json::object& message) {
    const auto& choices = message.at("choices").as_array();
    if (choices.empty()) return;
    const auto& choice = choices.front().as_object();
    if (const auto* reason = choice.if_contains("finish_reason"); reason && !reason->is_null())
        stopReason_ = stringValue(*reason);
    const auto* delta = choice.if_contains("delta");
    if (!delta || delta->is_null()) return;
    const auto& fields = delta->as_object();
    if (const auto* content = fields.if_contains("content"); content && !content->is_null())
        text(stringValue(*content));
    const auto* calls = fields.if_contains("tool_calls");
    if (!calls || calls->is_null()) return;
    for (const auto& fragment : calls->as_array()) {
        const auto& call = fragment.as_object();
        const auto index = indexOf(call, 4);
        if (blocks_.size() <= index) blocks_.resize(index + 1);
        auto& saved = blocks_[index].content;
        appendField(saved, "id", call);
        if (const auto* type = call.if_contains("type"); type && !type->is_null()) saved["type"] = *type;
        if (const auto* function = call.if_contains("function"); function && !function->is_null()) {
            if (!saved.contains("function")) saved["function"] = json::object{};
            appendField(saved.at("function").as_object(), "name", function->as_object());
            appendField(saved.at("function").as_object(), "arguments", function->as_object());
        }
    }
}

void ModelStream::anthropic(const json::object& message) {
    const auto type = stringValue(message.at("type"));
    if (type == "message_delta") {
        const auto* reason = message.at("delta").as_object().if_contains("stop_reason");
        if (reason && !reason->is_null()) stopReason_ = stringValue(*reason);
    } else if (type == "message_stop") {
        stopped_ = true;
    } else if (type == "content_block_start") {
        const auto index = indexOf(message, 256);
        if (index != blocks_.size()) throw std::runtime_error("unexpected content block");
        blocks_.push_back({message.at("content_block").as_object(), {}, false});
        if (blocks_.back().content.at("type") == "text") text(stringValue(blocks_.back().content.at("text")));
    } else if (type == "content_block_delta" || type == "content_block_stop") {
        auto& block = blocks_.at(indexOf(message, blocks_.size()));
        if (block.closed) throw std::runtime_error("model content block already closed");
        if (type == "content_block_stop") {
            if (!block.input.empty()) block.content["input"] = json::parse(block.input).as_object();
            block.closed = true;
            return;
        }
        const auto& delta = message.at("delta").as_object();
        const auto kind = stringValue(delta.at("type"));
        if (kind == "text_delta" && block.content.at("type") == "text") {
            appendField(block.content, "text", delta);
            text(stringValue(delta.at("text")));
        } else if (kind == "input_json_delta" && block.content.at("type") == "tool_use") {
            block.input += stringValue(delta.at("partial_json"));
        } else if (block.content.at("type") == "thinking") {
            if (kind == "thinking_delta") appendField(block.content, "thinking", delta);
            if (kind == "signature_delta") appendField(block.content, "signature", delta);
        }
    }
}

json::object ModelStream::finish() const {
    if (!buffer_.empty() || !data_.empty()) throw std::runtime_error("truncated model stream");
    json::array blocks;
    if (protocol_ == ModelProtocol::AnthropicMessages) {
        if (!stopped_) throw std::runtime_error("incomplete model stream");
        for (const auto& block : blocks_) {
            if (!block.closed) throw std::runtime_error("incomplete model block");
            blocks.push_back(block.content);
        }
        return decodeModelResponse(protocol_, {{"role", "assistant"}, {"content", blocks}, {"stop_reason", stopReason_}});
    }
    if ((!stopped_ && stopReason_.empty()) ||
        (!stopReason_.empty() && stopReason_ != "stop" && stopReason_ != "length" && stopReason_ != "tool_calls") ||
        (stopReason_ == "tool_calls" && blocks_.empty()) ||
        ((stopReason_ == "length" || stopReason_ == "stop") && !blocks_.empty()))
        throw std::runtime_error("incomplete model stream");
    for (const auto& block : blocks_) blocks.push_back(block.content);
    return {{"role", "assistant"}, {"content", content_}, {"tool_calls", blocks}};
}
