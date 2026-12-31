#include "tools/ToolRegistry.h"
#include "tools/BailianKnowledge.h"
#include "tools/McpWebSearch.h"

#include <ctime>
#include <stdexcept>
#include <utility>

namespace {

namespace json = boost::json;

std::string getTime(const boost::json::object&) {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);

    char buffer[64];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M:%S %z", &local);
    return buffer;
}

json::object queryParameters(const std::string& description) {
    return {
        {"type", "object"},
        // properties 规定这个对象有哪些字段。
        {"properties", json::object{{"query", json::object{{"type", "string"}, {"description", description}}}}},
        {"required", json::array{"query"}},
        {"additionalProperties", false},  // 不允许额外参数
    };
}

json::object mcpCallParameters() {
    json::object properties;
    properties["server_code"] = json::object{{"type", "string"}, {"description", "目标 AutoMCP 服务的标识"}};
    properties["tool_name"] = json::object{{"type", "string"}, {"description", "目标服务中的工具名称"}};
    properties["params"] = json::object{{"type", "object"}, {"description", "符合目标工具参数格式的 JSON 对象"}};
    return {
        {"type", "object"},
        {"properties", std::move(properties)},
        {"required", json::array{"server_code", "tool_name", "params"}},
        {"additionalProperties", false},
    };
}

}  // namespace

ToolRegistry::ToolRegistry() {
    registerTool("get_time", "获取服务器当前时间和时区。",
                 {{"type", "object"}, {"properties", json::object{}}, {"additionalProperties", false}}, getTime);
    if (mcpSearchConfigured()) {
        registerTool("web_search", "联网搜索公开信息和天气。",queryParameters("简洁的搜索内容"), mcpWebSearch);
        registerTool("mcp_discover", "需要了解可用工具或参数格式时，查询 AutoMCP 工具信息。",
                     queryParameters("用中文描述所需工具的能力"), mcpDiscoverTools);
        registerTool("mcp_call", "根据服务标识、工具名称和参数直接调用 AutoMCP 工具。",
                     mcpCallParameters(), mcpCallTool);
    }
    if (knowledgeSearchConfigured()) {
        registerTool("knowledge_search", "检索已配置的百炼知识库；回答知识库或 C++ 项目问题时优先使用并注明来源。",
                     queryParameters("需要从知识库检索的问题"), knowledgeSearch);
    }
}

void ToolRegistry::registerTool(const std::string& name, std::string description,
                                json::object parameters, Tool handler) {
    auto [it, inserted] = tools_.try_emplace(name);
    auto& tool = it->second;
    if (inserted) tool.position = tools_.size() - 1;
    tool.description = std::move(description);
    tool.parameters = std::move(parameters);
    tool.handler = std::move(handler);
}

bool ToolRegistry::contains(const std::string& name) const {
    return tools_.find(name) != tools_.end();
}

json::array ToolRegistry::definitions() const {
    json::array definitions;
    definitions.resize(tools_.size());
    for (const auto& [name, tool] : tools_) {
        json::object function{
            {"name", name},
            {"description", tool.description},
            {"parameters", tool.parameters},
        };
        definitions[tool.position] = json::object{{"type", "function"}, {"function", std::move(function)}};
    }
    return definitions;
}

std::string ToolRegistry::invoke(const std::string& name, const boost::json::object& args) const {
    const auto it = tools_.find(name);
    if (it == tools_.end()) throw std::invalid_argument("unknown tool");
    return it->second.handler(args);
}
