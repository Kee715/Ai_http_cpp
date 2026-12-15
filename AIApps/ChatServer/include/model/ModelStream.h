#pragma once

#include "model/ModelProtocol.h"
#include <functional>
#include <string_view>
#include <vector>

using ModelTextSink = std::function<void(const std::string&)>;

class ModelStream {
public:
    ModelStream(ModelProtocol protocol, const ModelTextSink& onText);
    void append(std::string_view bytes);
    boost::json::object finish() const;

private:
    struct Block {
        boost::json::object content;
        std::string input;
        bool closed = false;
    };
    void event();
    void openAI(const boost::json::object& message);
    void anthropic(const boost::json::object& message);
    void text(const std::string& value);

    ModelProtocol protocol_;
    ModelTextSink onText_;
    std::string buffer_;
    std::string data_;
    std::string content_;
    std::string stopReason_;
    bool stopped_ = false;
    std::vector<Block> blocks_;
};
