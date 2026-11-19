#include "router/Router.h"
#include <stdexcept>
#include <string>

void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }
bool bodyHas(const HttpResponse& response, const std::string& text) {
    return response.serialize().find(text) != std::string::npos;
}
int main() {
    Router router;
    router.addRoute("GET", "/users/:userId/sessions/:id", [](const HttpRequest& req) {
        return HttpResponse(200, "OK", req.pathParams.at("userId") + ":" + req.pathParams.at("id"));
    });
    router.addRoute("GET", "/users/me/sessions/1", [](const HttpRequest&) { return HttpResponse(200, "OK", "exact"); });
    HttpRequest req; req.method = "GET"; req.path = "/users/alice/sessions/42";
    require(bodyHas(router.route(req), "alice:42"), "dynamic parameters not extracted");
    req.path = "/users/me/sessions/1";
    require(bodyHas(router.route(req), "exact"), "exact route should win");
    req.path = "/users//sessions/1";
    require(bodyHas(router.route(req), "404 Not Found"), "empty parameter should not match");
    req.path = "/users/alice/sessions/42"; req.method = "POST";
    require(bodyHas(router.route(req), "404 Not Found"), "wrong method should not match");
    bool duplicate = false;
    try { router.addRoute("GET", "/users/:other/sessions/:different", [](const HttpRequest&) { return HttpResponse(200,"OK",""); }); }
    catch (const std::invalid_argument&) { duplicate = true; }
    require(duplicate, "ambiguous parameter names should be rejected");
}
