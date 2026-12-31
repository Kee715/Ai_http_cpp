#pragma once

#include <boost/json.hpp>

#include <cstddef>
#include <functional>
#include <map>
#include <string>

class ToolRegistry {
public:
    using Tool = std::function<std::string(const boost::json::object&)>;

    ToolRegistry();
    // 工具说明和执行函数一起注册，同名工具会被替换。
    void registerTool(const std::string& name, std::string description,
                      boost::json::object parameters, Tool handler);
    bool contains(const std::string& name) const;
    boost::json::array definitions() const;
    std::string invoke(const std::string& name, const boost::json::object& args) const;

private:
    struct ToolInfo {
        std::string description;
        boost::json::object parameters;
        Tool handler;
        std::size_t position = 0;  // 保留注册顺序，避免按 map 的键名重新排序。
    };

    std::map<std::string, ToolInfo> tools_;
};
