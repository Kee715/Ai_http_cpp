#include "model/ModelHttpClient.h"

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <curl/curl.h>

#include <algorithm>
#include <chrono>
#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <utility>

namespace {//命名空间中的存储变量具有静态存储器，多个线程调用它只会生成一份命名空间中的对象

constexpr std::size_t maxIdleConnections = 16;
// 管理单次网络传输的句柄
using CurlPtr = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
// 管理和驱动一个或多个传输的句柄s
using MultiPtr = std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)>;

struct Transfer {
    MultiPtr multi{curl_multi_init(), curl_multi_cleanup};
    CurlPtr easy{curl_easy_init(), curl_easy_cleanup};
};
//和llm请求连接
struct IdleConnection {
    std::string baseUrl;
    Transfer handle;//网络传输句柄
};

std::mutex poolMutex;
std::list<IdleConnection> idleConnections;//curl连接池
//借curl连接
Transfer acquireConnection(const std::string& baseUrl) {
    {
        std::lock_guard<std::mutex> lock(poolMutex);
        auto it = std::find_if(idleConnections.begin(), idleConnections.end(),
                               [&](const auto& entry) { return entry.baseUrl == baseUrl; });
        if (it != idleConnections.end()) {
            auto handle = std::move(it->handle);
            idleConnections.erase(it);
            return handle;
        }
    }

    Transfer handle;
    curl_multi_setopt(handle.multi.get(), CURLMOPT_MAXCONNECTS, 1L);
    return handle;
}
//归还curl连接
void releaseConnection(const std::string& baseUrl, Transfer handle) {
    curl_easy_reset(handle.easy.get());//重置请求配置，保留可复用的连接等内部资源。
    std::list<IdleConnection> entry;
    entry.push_front({baseUrl, std::move(handle)});

    std::lock_guard<std::mutex> lock(poolMutex);
    idleConnections.splice(idleConnections.begin(), entry);//将链表节点从一个链表转移到另一个链表，不需要复制节点内的对象。
    if (idleConnections.size() > maxIdleConnections) {
        entry.splice(entry.begin(), idleConnections, std::prev(idleConnections.end()));//将末尾指针往前移一位，但是末尾元素并没有删除
    }
}
//curl字符串指针
class Headers {
public:
    ~Headers() { curl_slist_free_all(list_); }//释放整条链表

    void add(const std::string& value) {
        list_ = curl_slist_append(list_, value.c_str());//向链表末尾追加字符串，返回链表头指针
    }
    curl_slist* get() const { return list_; }

private:
    //libcurl 提供的字符串单向链表
    curl_slist* list_ = nullptr;
};

struct ResponseBody {
    ModelStream* stream = nullptr;  // 指定协议和吐字回调的modelstream
    std::string buffered;//临时缓冲区
};
// | `data` | 本次接收到的数据的起始地址 |
// | `size` | 每个数据单元的字节数 |
// | `count` | 数据单元数量 |
// | `userData` | 调用方预先传给 libcurl 的自定义数据指针 |
std::size_t writeBody(char* data, std::size_t size, std::size_t count, void* userData) {
    auto& output = *static_cast<ResponseBody*>(userData);
    const std::size_t bytes = size * count;
    try {
        if (output.stream) output.stream->append(std::string_view(data, bytes));
        else output.buffered.append(data, bytes);
    } catch (...) {
        return 0;
    }
    return bytes;
}
//从配置中获取，并添加认证请求头链表
void addAuthHeaders(Headers& headers, const UserModelConfig& config) {
    headers.add("Content-Type: application/json");
    if (config.protocol == ModelProtocol::AnthropicMessages) {//anthropic请求头
        headers.add("x-api-key: " + config.apiKey);
        headers.add("anthropic-version: 2023-06-01");
    } else {
        headers.add("Authorization: Bearer " + config.apiKey);//openai请求头
    }
}

// 异步网络传输
boost::asio::awaitable<void> transferAsync(Transfer& transfer) {
    auto* multi = transfer.multi.get();
    auto* easy = transfer.easy.get();
    curl_multi_add_handle(multi, easy);//将 easy 句柄加入 multi，由 multi 管理其传输过程

    struct Detach {
        CURLM* multi;
        CURL* easy;
        ~Detach() { curl_multi_remove_handle(multi, easy); }
    } detach{multi, easy};
    //定时器
    boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);//获取当前协程所属的执行器，定时器结束后需要指定哪个执行器来做任务调度

    for (;;) {
        int running = 0;
        //&running：传出参数，由函数写入仍在传输中的任务数量。
        if (curl_multi_perform(multi, &running) != CURLM_OK) break;//推动当前网络传输，不会一直等待整个请求完成
        if (!running) {
            int remaining = 0;
            //remaining：传出参数，取出之后，消息队列中剩余的消息数量。
            auto* message = curl_multi_info_read(multi, &remaining);//从 multi 内部的消息队列中取出一条传输结果消息。
            if (message && message->msg == CURLMSG_DONE && message->data.result == CURLE_OK) {
                co_return;//正常结束协程
            }
            break;
        }
        timer.expires_after(std::chrono::milliseconds(10));//10毫秒到期
        co_await timer.async_wait(boost::asio::use_awaitable);//异步等待异步等待定时器到期
    }
    throw ModelHttpError(0, "model network request failed");
}
//向llm发送请求，并且异步等待模型响应
boost::asio::awaitable<boost::json::object> performModelRequest(const UserModelConfig& config, ModelOperation operation,const boost::json::object* payload, ModelStream* stream) {
    const auto url = UserModelConfig::buildEndpointUrl(config.baseUrl, config.protocol, operation);

    auto transfer = acquireConnection(config.baseUrl);//借连接
    auto* curl = transfer.easy.get();

    Headers headers;
    addAuthHeaders(headers, config);

    ResponseBody responseBody{stream, {}};
    const std::string requestBody = payload ? boost::json::serialize(*payload) : std::string{};

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());//设置请求地址
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers.get());//设置请求头
    if (payload) {//请求体存在，则设置请求体
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, requestBody.c_str());//设置 POST 请求体
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(requestBody.size()));//	设置请求体字节数
    }
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeBody);//	设置接收响应正文的回调函数
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &responseBody);//设置传递给回调函数的自定义数据指针
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);//	设置建立连接的超时时间
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, operation == ModelOperation::ListModels ? 12L : 45L);//设置整个请求的超时时间
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);//	禁止 libcurl 使用信号机制，适用于多线程环境

    co_await transferAsync(transfer);//等待异步传输

    long status = 0;
    if (curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) != CURLE_OK ||//用于获取本次 HTTP 响应的状态码
        status < 200 || status >= 300) {
        throw ModelHttpError(status, "model provider returned an error");
    }
    releaseConnection(config.baseUrl, std::move(transfer));//归还连接

    if (stream) co_return stream->finish();

    boost::system::error_code error;
    const auto response = boost::json::parse(responseBody.buffered, error);
    if (error || !response.is_object()) {
        throw ModelHttpError(status, "invalid model response");
    }
    co_return response.as_object();
}

}  // namespace
//为performModelRequest赋予流式输出实例
boost::asio::awaitable<boost::json::object> streamModelMessage(
    const UserModelConfig& config, const boost::json::object& payload,
    const ModelTextSink& onText, std::string outputPrefix) {
    ModelStream stream(config.protocol, onText, std::move(outputPrefix));
    co_return co_await performModelRequest(config, ModelOperation::Chat, &payload, &stream);
}
//展示可用模型
std::vector<ModelInfo> listAvailableModels(const UserModelConfig& config) {
    //创建事件循环
    boost::asio::io_context loop;
    //提交协程任务
    auto future = boost::asio::co_spawn(loop,performModelRequest(config, ModelOperation::ListModels, nullptr, nullptr),boost::asio::use_future);
    loop.run();

    const auto response = future.get();//获取执行结果
    const auto* data = response.if_contains("data");
    if (!data || !data->is_array()) throw std::runtime_error("invalid model list");

    std::vector<ModelInfo> models;
    std::set<std::string> seen;
    for (const auto& value : data->as_array()) {
        if (!value.is_object()) continue;
        const auto* id = value.as_object().if_contains("id");
        if (!id || !id->is_string() || id->as_string().empty()) continue;

        std::string modelId(id->as_string());
        std::string name = modelId;
        if (const auto* display = value.as_object().if_contains("display_name");
            display && display->is_string() && !display->as_string().empty()) {
            name = std::string(display->as_string());
        }
        if (seen.insert(modelId).second) {
            models.push_back({std::move(modelId), std::move(name)});
        }
    }
    return models;
}

void clearModelConnections() {
    std::lock_guard<std::mutex> lock(poolMutex);
    idleConnections.clear();
}
