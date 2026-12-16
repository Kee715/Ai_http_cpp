#include "http/HttpContext.h"
#include "middleware/CorsMiddleware.h"
#include "middleware/MiddlewareChain.h"

#include <memory>
#include <stdexcept>
#include <string>

namespace {
using Result = HttpContext::Result;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void checkFragmentedRequest() {
    HttpContext context;
    muduo::net::Buffer buffer;
    buffer.append("POST /chat/stream?lang=zh HTTP/1.1\r\n"
                  "X-Test:\t Foo  Bar \t\r\n"
                  "cOOkie: theme=dark;\t auth_session=AbC==; auth_session=second\r\n"
                  "CONTENT-LENGTH:\t5 \r\n\r\n H");
    require(context.parse(&buffer) == Result::NeedMore, "incomplete body");
    require(buffer.readableBytes() == 2, "partial body consumed");
    bool blocked = false;
    try { context.request(); } catch (const std::logic_error&) { blocked = true; }
    require(blocked, "incomplete request exposed");

    buffer.append("i \nextra");
    require(context.parse(&buffer) == Result::Complete, "complete body");
    const auto& request = context.request();
    require(request.path() == "/chat/stream" && request.query() == "lang=zh", "request target");
    require(request.getHeader("X-TEST") == "Foo  Bar", "header case or whitespace");
    require(request.getCookie("auth_session") == "AbC==", "cookie value changed");
    require(request.getCookie("AUTH_SESSION").empty(), "cookie name must be case sensitive");
    require(request.body() == " Hi \n" && buffer.readableBytes() == 5, "body bytes changed");
}

void checkQuery() {
    HttpContext context;
    muduo::net::Buffer buffer;
    const std::string raw = "tag=c%2B%2B&tag=two+words&%6Eame=%E4%B8%AD%26%3D=x&flag&empty=";
    buffer.append("GET /items?" + raw + " HTTP/1.1\r\n\r\n");
    require(context.parse(&buffer) == Result::Complete, "query rejected");
    const auto& req = context.request();
    require(req.query() == raw && req.path() == "/items", "query or path changed");
    require(req.getQueryParam("tag") == "c++" && req.queryParams().at("tag").at(1) == "two words",
            "query encoding or duplicate order");
    require(req.getQueryParam("name") == "中&==x", "escaped delimiter or UTF-8 decoded incorrectly");
    require(req.queryParams().at("flag").front().empty() && req.queryParams().at("empty").front().empty()
            && !req.queryParams().count("missing"), "empty query value lost");
}

void checkError(const std::string& lines, int status) {
    HttpContext context;
    muduo::net::Buffer buffer;
    buffer.append(lines + "\r\n\r\n");
    require(context.parse(&buffer) == Result::Error && context.errorStatus() == status,
            "unexpected request validation result");
}

HttpResponse preflight(const std::string& fields, const std::string& method = "POST") {
    HttpContext context;
    muduo::net::Buffer buffer;
    buffer.append("OPTIONS /chat/stream HTTP/1.1\r\n"
                  "oRiGin:\t https://app.example \t\r\n"
                  "Access-Control-Request-Method: " + method + "\r\n" + fields + "\r\n");
    require(context.parse(&buffer) == Result::Complete, "preflight parsing failed");
    MiddlewareChain chain;
    chain.add(std::make_shared<CorsMiddleware>("https://app.example"));
    return chain.process(context.request(), [](const HttpRequest&) -> HttpResponse {
        throw std::runtime_error("preflight reached router");
    });
}
} // namespace

int main() {
    checkFragmentedRequest();
    checkQuery();
    for (const auto* query : {"x=%", "x=%A", "x=%zz", "x=%00", "x=%0D", "=oops"})
        checkError(std::string("GET /?") + query + " HTTP/1.1", 400);
    require(preflight("", "DELETE").status() == 204, "session deletion blocked");
    require(preflight("", "PATCH").status() == 403, "unexpected method allowed");
    checkError("G@T / HTTP/1.1", 400);
    checkError("GET / HTTP/1.1\r\nBad Name: 1", 400);
    checkError("GET / HTTP/1.1\r\nX-Test: a\x01!", 400);
    checkError("POST / HTTP/1.1", 411);
    checkError("POST / HTTP/1.1\r\nContent-Length : 0", 400);
    checkError("POST / HTTP/1.1\r\nContent-Length: 0\r\ncontent-length: 0", 400);
    checkError("POST / HTTP/1.1\r\nContent-Length: 65537", 413);
    checkError("POST / HTTP/1.1\r\nContent-Length: 999999999999999999999999999", 413);

    const std::string prefix = "Access-Control-Request-Headers: ";
    const auto allowed = preflight(prefix + "CONTENT-Type,\t content-type \r\n");
    require(allowed.status() == 204 && allowed.serialize().find(
        "access-control-allow-origin: https://app.example\r\n") != std::string::npos,
        "allowed preflight missing CORS response");
    require(preflight("").status() == 204, "optional header list");
    require(preflight(prefix + "Content-Type,\r\n").status() == 403, "malformed list");
    require(preflight(prefix + "X-Test\r\n" + prefix + "Content-Type\r\n").status() == 403,
            "later field overwrote disallowed name");
}
