#include "StaticFileHandler.h"

#include <fstream>
#include <iterator>
#include <utility>

StaticFileHandler::StaticFileHandler(std::string filePath, std::string contentType)
    : filePath_(std::move(filePath)), contentType_(std::move(contentType)) {}

HttpResponse StaticFileHandler::handle(const HttpRequest&) const {
    std::ifstream file(filePath_, std::ios::binary);
    if (!file) {
        return HttpResponse(500, "Internal Server Error", R"({"error":"static file unavailable"})");
    }
    const std::string body((std::istreambuf_iterator<char>(file)),std::istreambuf_iterator<char>());

    HttpResponse response(200, "OK", body);
    response.setContentType(contentType_);
    return response;
}
