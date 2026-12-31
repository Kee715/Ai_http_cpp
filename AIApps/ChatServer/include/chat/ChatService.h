#pragma once

#include <utility>
#include <boost/asio/awaitable.hpp>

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

struct ChatSession;

class ChatService {
public:
    explicit ChatService(const std::string& username);
    const UserModelConfig* model() const { return configured_ ? &config_ : nullptr; }
    boost::asio::awaitable<std::string> ask(const ChatSession& session, const ToolRegistry& tools,const ModelTextSink& onText) const;
private:
    UserModelConfig config_;
    bool configured_ = false;
};
