#pragma once

#include "model/AIClient.h"
#include "model/UserModelConfig.h"
#include <stdexcept>

class AIConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class AIRequestError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class ChatService {
public:
    explicit ChatService(const std::string& username);
    std::string ask(const std::vector<ChatMessage>& history, const ToolRegistry& tools,
                    const ModelTextSink& onText = {}) const;
private:
    UserModelConfig config_;
    bool configured_ = false;
};
