#pragma once

#include "common/ChatMessage.h"
#include "model/ModelStream.h"
#include "model/UserModelConfig.h"
#include "tools/ToolRegistry.h"

#include <vector>
#include <string>
class AIClient{
public:
    explicit AIClient(const UserModelConfig& config);

    std::string ask(const std::vector<ChatMessage>& history, const ToolRegistry& tools,
                    const ModelTextSink& onText = {}) const;
private:
    UserModelConfig config_;
};
