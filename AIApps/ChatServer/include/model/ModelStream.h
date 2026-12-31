#pragma once

#include "model/ModelProtocol.h"
#include <functional>
#include <string>
#include <string_view>
#include <vector>

using ModelTextSink = std::function<void(const std::string&)>;

class ModelStream {
public:
    ModelStream(ModelProtocol protocol, const ModelTextSink& onText, std::string outputPrefix = {});

    void append(std::string_view bytes);//切行
    boost::json::object finish() const;//返回简化后的统一json格式，供后端使用

private:
    struct Block {
        boost::json::object content;
        std::string input;
        bool closed = false;
    };
    void event();//分拣台
    void openAI(const boost::json::object& message);//openai拆包
    void anthropic(const boost::json::object& message);//claude拆包
    void emitText(const boost::json::string& value);

    ModelProtocol protocol_;
    ModelTextSink onText_;//吐字回调
    std::string outputPrefix_;  // 只在本轮首次输出正文前发送，不写入模型消息。

    std::string buffer_;//缓冲区，未收到\n的数据就放这
    std::string data_;//当前事件暂存，json缓存的字符串
    std::string openAIText_;  // Anthropic 的正文已保存在原始内容块中。
    std::string stopReason_;//结束状态
    bool stopped_ = false;//结束状态
    std::vector<Block> blocks_;//工具调用
};
