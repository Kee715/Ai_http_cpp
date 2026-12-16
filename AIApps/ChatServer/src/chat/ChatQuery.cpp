#include "chat/ChatQuery.h"
#include "http/HttpRequest.h"

#include <charconv>
#include <limits>

namespace {
bool parseNumber(const std::string& text, std::size_t& number) {
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end;
}

// HTTP 层保留所有同名参数；这里的分页、排序和游标只能各出现一次。
bool parsePage(const HttpRequest& request, Page& page) {
    std::size_t number = 1;
    for (const auto& [key, values] : request.queryParams()) {
        if (values.size() != 1) return false;
        if (key == "page" && !parseNumber(values.front(), number)) return false;
        if (key == "limit" && !parseNumber(values.front(), page.limit)) return false;
    }
    if (!number || !page.limit || page.limit > 100 ||
        number - 1 > std::numeric_limits<std::size_t>::max() / page.limit) return false;
    page.offset = (number - 1) * page.limit;
    return true;
}
}

std::optional<SessionQuery> SessionQuery::parse(const HttpRequest& request) {
    SessionQuery query;
    if (!parsePage(request, query.page)) return std::nullopt;
    query.keyword = request.getQueryParam("keyword");
    if (query.keyword.size() > 256) return std::nullopt;
    if (request.queryParams().count("sort")) {
        const auto& sort = request.getQueryParam("sort");
        if (sort != "asc" && sort != "desc") return std::nullopt;
        query.descending = sort == "desc";
    }
    return query;
}

std::optional<HistoryQuery> HistoryQuery::parse(const HttpRequest& request) {
    HistoryQuery query;
    if (!parsePage(request, query.page)) return std::nullopt;
    const auto& params = request.queryParams();
    if (params.count("afterId") + params.count("beforeId") + params.count("page") > 1)
        return std::nullopt;
    if (params.count("beforeId") &&
        (!parseNumber(request.getQueryParam("beforeId"), query.beforeId.emplace()) || !*query.beforeId))
        return std::nullopt;
    if (params.count("afterId") && !parseNumber(request.getQueryParam("afterId"), query.afterId.emplace()))
        return std::nullopt;
    if (params.count("checkpoint")) {
        query.checkpoint = request.getQueryParam("checkpoint");
        if (!query.afterId || query.checkpoint.size() != 64 ||
            query.checkpoint.find_first_not_of("0123456789abcdef") != std::string::npos)
            return std::nullopt;
    }
    return query;
}
