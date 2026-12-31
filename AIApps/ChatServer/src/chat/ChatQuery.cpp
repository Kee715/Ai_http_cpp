#include "chat/ChatQuery.h"
#include "http/HttpRequest.h"

#include <charconv>
#include <limits>

namespace {
bool parseNumber(const std::string& text, std::size_t& number) {
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, number);//解析整数
    return result.ec == std::errc{} && result.ptr == end;
}

// HTTP 层保留所有同名参数；这里的分页和游标只能各出现一次。
// GET /chat/sessions?page=2&limit=20
bool parsePage(const HttpRequest& request, Page& page) {
    std::size_t number = 1;
    for (const auto& [key, values] : request.queryParams()) {
        if (values.size() != 1) return false;
        if (key == "page" && !parseNumber(values.front(), number)) return false;
        if (key == "limit" && !parseNumber(values.front(), page.limit)) return false;
    }
    if (!number || !page.limit || page.limit > 100 ||
        number - 1 > std::numeric_limits<std::size_t>::max() / page.limit)
        return false;
    page.offset = (number - 1) * page.limit;
    return true;
}
}

std::optional<SessionQuery> SessionQuery::parse(const HttpRequest& request) {
    SessionQuery query;                                       // 先拿一张空白表单
    if (!parsePage(request, query.page)) return std::nullopt; // 只校验并填好分页，填错就作废
    return query;                                             // 全部检查通过，交表！
}

std::optional<HistoryQuery> HistoryQuery::parse(const HttpRequest& request) {
    HistoryQuery query;
    if (!parsePage(request, query.page)) return std::nullopt;
    const auto& params = request.queryParams();
    // 规矩 1：afterId（往下拉新）、beforeId（往上翻旧）、page（按页翻）三者最多只能传一个！
    if (params.count("afterId") + params.count("beforeId") + params.count("page") > 1)
        return std::nullopt;

    // 规矩 2：如果传了 beforeId，必须能转成正整数（不能是 0）
    if (params.count("beforeId") &&(!parseNumber(request.queryParam("beforeId"), query.beforeId.emplace()) || !*query.beforeId))
        return std::nullopt;

    // 规矩 3：如果传了 afterId，必须能转成整数（允许是 0）
    if (params.count("afterId") && !parseNumber(request.queryParam("afterId"), query.afterId.emplace()))
        return std::nullopt;

    return query;
}
