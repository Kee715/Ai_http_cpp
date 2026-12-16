#pragma once

#include <cstddef>
#include <optional>
#include <string>

class HttpRequest;

struct Page {
    std::size_t offset = 0;
    std::size_t limit = 50;
};

struct SessionQuery {
    Page page;
    std::string keyword;
    bool descending = false;
    static std::optional<SessionQuery> parse(const HttpRequest& request);
};

struct HistoryQuery {
    Page page;
    // 消息按会话内顺序从 1 编号。翻旧记录用 beforeId，追加用 afterId。
    std::optional<std::size_t> beforeId;
    std::optional<std::size_t> afterId;
    std::string checkpoint;
    static std::optional<HistoryQuery> parse(const HttpRequest& request);
};
