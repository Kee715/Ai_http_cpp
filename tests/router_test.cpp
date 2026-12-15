#include "router/Router.h"
#include "http/HttpContext.h"
#include <stdexcept>
#include <string>

void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
bool bodyHas(const HttpResponse& response, const std::string& text) {
    return response.serialize().find(text) != std::string::npos;
}

HttpRequest request(const std::string& method, const std::string& path) {
    muduo::net::Buffer buffer;
    buffer.append(method + " " + path + " HTTP/1.1\r\nContent-Length: 0\r\n\r\n");
    HttpContext context;
    require(context.parse(&buffer) == HttpContext::Result::Complete, "request did not parse");
    return context.request();
}

int main() {
    Router router;
    router.addRoute("GET", "/users/:userId/sessions/:id", [](const HttpRequest& req) {
        return HttpResponse(200, "OK", req.pathParams().at("userId") + ":" + req.pathParams().at("id"));
    });
    router.addRoute("GET", "/users/me/sessions/1", [](const HttpRequest&) { return HttpResponse(200, "OK", "exact"); });
    const auto req = request("GET", "/users/alice/sessions/42?lang=zh");
    require(bodyHas(router.route(req), "alice:42"), "dynamic parameters not extracted");
    require(req.pathParams().empty() && req.query() == "lang=zh", "routing modified original request");
    require(bodyHas(router.route(request("GET", "/users/me/sessions/1")), "exact"), "exact route should win");
    require(router.route(request("GET", "/users//sessions/1")).status() == 404, "empty parameter should not match");
    require(router.route(request("POST", "/users/alice/sessions/42")).status() == 404, "wrong method should not match");
    bool duplicate = false;
    try { router.addRoute("GET", "/users/:other/sessions/:different", [](const HttpRequest&) { return HttpResponse(200,"OK",""); }); }
    catch (const std::invalid_argument&) { duplicate = true; }
    require(duplicate, "ambiguous parameter names should be rejected");
}
