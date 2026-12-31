#pragma once

#include <cstddef>
#include <optional>

class HttpRequest;

struct Page {
    std::size_t offset = 0;  // 跳过前面多少条（比如第 2 页每页 20 条，就跳过前 20 条）
    std::size_t limit = 50;  // 这次最多拿多少条（默认 50 条）
};

struct SessionQuery {
    Page page;               // 要拿第几页、拿几条
    // 唯一的成员函数：把 HttpRequest 翻译成这张申请表
    static std::optional<SessionQuery> parse(const HttpRequest& request);
};

struct HistoryQuery {
    Page page;                           // 一次最多拿几条 / 或普通按页翻
    std::optional<std::size_t> beforeId; // “往上翻旧消息”：拿哪条编号之前的？没传就是空
    std::optional<std::size_t> afterId;  // “往下拉新消息”：拿哪条编号之后的？没传就是空

    static std::optional<HistoryQuery> parse(const HttpRequest& request);
};
