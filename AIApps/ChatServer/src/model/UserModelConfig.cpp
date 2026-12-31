#include "model/UserModelConfig.h"
#include "storage/DbConnectionPool.h"

#include <cppconn/connection.h>
#include <cppconn/prepared_statement.h>
#include <cppconn/resultset.h>
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using json = nlohmann::json;
using CipherContext = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

// 主密钥目录仅用于存放加密数据库密文所需的 master.key，用户配置本身统一存 MySQL。
const std::string keyDirectory = [] {
    const char* path = std::getenv("AI_MODEL_CONFIG_DIR");
    return path && *path ? std::string(path) : std::string(".model-config");
}();

//将data数据去拿不写入fd
void writeAll(int fd, const unsigned char* data, size_t size) {
    while (size > 0) {
        const ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("无法写入模型配置密钥");
        data += n;
        size -= static_cast<size_t>(n);
    }
}

//
std::array<unsigned char, 32> masterKey() {
    mkdir(keyDirectory.c_str(), 0700);
    const std::string path = keyDirectory + "/master.key";
    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) throw std::runtime_error("无法打开模型配置密钥");

    struct stat st{};
    fstat(fd, &st);
    std::array<unsigned char, 32> key{};
    if (st.st_size == 0) {
        RAND_bytes(key.data(), static_cast<int>(key.size()));
        (void)write(fd, key.data(), key.size());
    } else {
        (void)pread(fd, key.data(), key.size(), 0);
    }
    close(fd);
    return key;
}
//编码
std::string hexEncode(const unsigned char* data, size_t length) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (size_t i = 0; i < length; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 15]);
    }
    return out;
}
//解码
std::vector<unsigned char> hexDecode(const std::string& text) {
    auto digit = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    std::vector<unsigned char> out;
    out.reserve(text.size() / 2);
    for (size_t i = 0; i + 1 < text.size(); i += 2) {
        const int high = digit(text[i]);
        const int low = digit(text[i + 1]);
        if (high < 0 || low < 0) throw std::runtime_error("模型配置损坏");
        out.push_back(static_cast<unsigned char>((high << 4) | low));
    }
    return out;
}
//apikey加密
json encryptConfig(const std::string& userId, const UserModelConfig& config) {
    const auto key = masterKey();
    std::array<unsigned char, 12> iv{};
    std::array<unsigned char, 16> tag{};
    if (RAND_bytes(iv.data(), static_cast<int>(iv.size())) != 1) {
        throw std::runtime_error("无法生成随机数");
    }

    CipherContext ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    const auto protocol = protocolName(config.protocol);
    const std::string aad = userId + "\n" + config.baseUrl + "\n" + protocol;
    std::vector<unsigned char> ciphertext(config.apiKey.size() + 16);
    int chunk = 0;
    int total = 0;

    if (!ctx ||
        EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), iv.data()) != 1 ||
        EVP_EncryptUpdate(ctx.get(), nullptr, &chunk,
                          reinterpret_cast<const unsigned char*>(aad.data()),
                          static_cast<int>(aad.size())) != 1 ||
        EVP_EncryptUpdate(ctx.get(), ciphertext.data(), &chunk,
                          reinterpret_cast<const unsigned char*>(config.apiKey.data()),
                          static_cast<int>(config.apiKey.size())) != 1) {
        throw std::runtime_error("模型密钥加密失败");
    }
    total = chunk;
    if (EVP_EncryptFinal_ex(ctx.get(), ciphertext.data() + total, &chunk) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, static_cast<int>(tag.size()), tag.data()) != 1) {
        throw std::runtime_error("模型密钥加密失败");
    }
    total += chunk;

    return {
        {"baseUrl", config.baseUrl},
        {"model", config.model},
        {"protocol", protocol},
        {"iv", hexEncode(iv.data(), iv.size())},
        {"tag", hexEncode(tag.data(), tag.size())},
        {"ciphertext", hexEncode(ciphertext.data(), static_cast<size_t>(total))},
    };
}
//api解密
std::string decryptApiKey(const std::string& userId, const json& value) {
    const auto key = masterKey();
    const auto iv = hexDecode(value.at("iv").get<std::string>());
    auto tag = hexDecode(value.at("tag").get<std::string>());
    const auto ciphertext = hexDecode(value.at("ciphertext").get<std::string>());

    CipherContext ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    std::string aad = userId + "\n" + value.at("baseUrl").get<std::string>();
    if (value.contains("protocol")) {
        aad += "\n" + value.at("protocol").get<std::string>();
    }

    std::vector<unsigned char> plaintext(ciphertext.size() + 16);
    int chunk = 0;
    int total = 0;

    if (!ctx ||
        EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(iv.size()), nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), iv.data()) != 1 ||
        EVP_DecryptUpdate(ctx.get(), nullptr, &chunk,
                          reinterpret_cast<const unsigned char*>(aad.data()),
                          static_cast<int>(aad.size())) != 1 ||
        EVP_DecryptUpdate(ctx.get(), plaintext.data(), &chunk,
                          ciphertext.data(), static_cast<int>(ciphertext.size())) != 1) {
        throw std::runtime_error("模型密钥解密失败");
    }
    total = chunk;
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, static_cast<int>(tag.size()), tag.data()) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), plaintext.data() + total, &chunk) != 1) {
        throw std::runtime_error("模型密钥解密失败");
    }
    total += chunk;
    return std::string(reinterpret_cast<const char*>(plaintext.data()), static_cast<size_t>(total));
}

std::string requiredText(const boost::json::object& input, const char* field, const char* error) {
    const auto* value = input.if_contains(field);
    if (!value || !value->is_string() || value->as_string().empty()) throw ModelConfigInputError(error);
    return std::string(value->as_string());
}

}  // namespace

UserModelConfig UserModelConfig::fromInput(const std::string& username, const boost::json::object& input,
                                           ModelOperation operation) {
    UserModelConfig config;
    config.baseUrl = requiredText(input, "baseUrl", "请输入 HTTPS Base URL");
    if (operation == ModelOperation::Chat) {
        config.model = requiredText(input, "model", "请选择模型或输入模型 ID");
    }
    if (const auto* protocol = input.if_contains("protocol")) {
        const char* error = "请选择 OpenAI 或 Anthropic 协议";
        if (!protocol->is_string()) throw ModelConfigInputError(error);
        try {
            config.protocol = parseProtocol(std::string(protocol->as_string()));
        } catch (const std::invalid_argument&) {
            throw ModelConfigInputError(error);
        }
    }

    // 缺少字段是输入错误，显式传空字符串才表示沿用已保存的密钥。
    const auto* key = input.if_contains("apiKey");
    if (!key || !key->is_string()) throw ModelConfigInputError("请输入有效的 API Key");
    config.apiKey = std::string(key->as_string());
    std::string endpoint;
    try {
        endpoint = buildEndpointUrl(config.baseUrl, config.protocol, operation);
    } catch (const std::runtime_error& error) {
        throw ModelConfigInputError(error.what());
    }
    if (!config.apiKey.empty()) return config;

    UserModelConfig existing;
    if (!load(username, existing) || existing.apiKey.empty()) throw ModelConfigInputError("请输入 API Key");
    if (existing.protocol != config.protocol ||
        buildEndpointUrl(existing.baseUrl, existing.protocol, operation) != endpoint) {
        throw ModelConfigInputError("更换 Base URL 或协议后，请重新输入 API Key");
    }
    config.apiKey = std::move(existing.apiKey);
    return config;
}

//查询用户配置并且加载到成员变量中
bool UserModelConfig::load(const std::string& userId, UserModelConfig& config) {
    auto conn = DbConnectionPool::instance().acquire();
    std::unique_ptr<sql::PreparedStatement> stmt(
        conn->prepareStatement("SELECT config_json FROM user_model_configs WHERE username = ?")
    );
    stmt->setString(1, userId);

    std::unique_ptr<sql::ResultSet> row(stmt->executeQuery());
    if (!row->next() || row->isNull(1)) {
        return false;
    }

    const std::string raw = row->getString(1);
    if (raw.empty()) return false;

    const auto value = json::parse(raw);
    config.baseUrl = value.at("baseUrl").get<std::string>();
    config.model = value.at("model").get<std::string>();
    config.protocol = parseProtocol(value.value("protocol", std::string("openai_chat_completions")));
    config.apiKey = decryptApiKey(userId, value);
    return true;
}
//将用户配置保存在数据库
UserModelConfig UserModelConfig::save(const std::string& username, const boost::json::object& input) {
    auto config = fromInput(username, input, ModelOperation::Chat);
    const std::string data = encryptConfig(username, config).dump();
    auto conn = DbConnectionPool::instance().acquire();
    std::unique_ptr<sql::PreparedStatement> stmt(
        conn->prepareStatement(
            "INSERT INTO user_model_configs (username, config_json) VALUES (?, ?) "
            "ON DUPLICATE KEY UPDATE config_json = VALUES(config_json)"
        )
    );
    stmt->setString(1, username);
    stmt->setString(2, data);
    stmt->executeUpdate();
    return config;
}
//移除用户配置
void UserModelConfig::remove(const std::string& userId) {
    auto conn = DbConnectionPool::instance().acquire();
    std::unique_ptr<sql::PreparedStatement> stmt(
        conn->prepareStatement("DELETE FROM user_model_configs WHERE username = ?")
    );
    stmt->setString(1, userId);
    stmt->executeUpdate();
}
// url
// ├── SCHEME   https
// ├── HOST     api.example.com
// ├── PATH     /v1
// ├── QUERY    无
// └── FRAGMENT 无
// base："https://api.example.com/v1"
//返回一个最终请求响应的url
std::string UserModelConfig::buildEndpointUrl(const std::string& base, ModelProtocol protocol, ModelOperation operation) {
    //创建url对象的智能指针
    std::unique_ptr<CURLU, decltype(&curl_url_cleanup)> url(curl_url(), curl_url_cleanup);
    if (!url || curl_url_set(url.get(), CURLUPART_URL, base.c_str(), 0) != CURLUE_OK) {
        throw std::runtime_error("API 地址无效");
    }
    //取url的各个相应部分的lambda
    auto getPart = [&](CURLUPart part) -> std::string {
        char* raw = nullptr;
        if (curl_url_get(url.get(), part, &raw, 0) != CURLUE_OK) return {};
        std::string value(raw);
        curl_free(raw);
        return value;
    };
    //获取https
    if (getPart(CURLUPART_SCHEME) != "https" || getPart(CURLUPART_HOST).empty()) {
        throw std::runtime_error("请输入有效的 HTTPS API 地址");
    }

    std::string path = getPart(CURLUPART_PATH);
    while (!path.empty() && path.back() == '/') path.pop_back();
    if (path.ends_with("/models") || path.ends_with("/messages") || path.ends_with("/chat/completions")) {
        throw ModelConfigInputError("请填写 HTTPS 基础地址，例如 https://api.example.com/v1，去掉末尾的 /models、/messages 或 /chat/completions");
    }

    const auto chatSuffix = protocol == ModelProtocol::AnthropicMessages ? "/messages" : "/chat/completions";
    if (path.empty() && protocol == ModelProtocol::AnthropicMessages) path = "/v1";
    path += operation == ModelOperation::ListModels ? "/models" : chatSuffix;

    if (curl_url_set(url.get(), CURLUPART_PATH, path.c_str(), 0) != CURLUE_OK) {
        throw std::runtime_error("API 地址无效");
    }
    if (protocol == ModelProtocol::AnthropicMessages && operation == ModelOperation::ListModels) {
        if (curl_url_set(url.get(), CURLUPART_QUERY, "limit=1000", CURLU_APPENDQUERY) != CURLUE_OK) {
            throw std::runtime_error("无法设置模型列表分页参数");
        }
    }
    return getPart(CURLUPART_URL);//返回最后请求的url
}
