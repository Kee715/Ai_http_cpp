#include "chat/GenerationQueue.h"

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <chrono>
#include <future>
#include <stdexcept>
#include <vector>

using namespace std::chrono_literals;

void check(bool condition) {
    if (!condition) throw std::runtime_error("generation queue invariant failed");
}

int main() {
    // 只有一个生成线程。A 主动挂起，B 仍须能运行，A 的第二项则必须等待。
    std::promise<void> started;
    std::promise<void> release;
    auto gate = release.get_future();
    std::promise<void> bFinished;
    std::vector<int> order;
    GenerationQueue queue(1, 3);
    auto first = [&]() -> boost::asio::awaitable<void> {
        started.set_value();
        boost::asio::steady_timer timer(co_await boost::asio::this_coro::executor);
        while (gate.wait_for(0ms) != std::future_status::ready) {
            timer.expires_after(5ms);
            co_await timer.async_wait(boost::asio::use_awaitable);
        }
        throw std::runtime_error("simulated upstream failure");
    };
    auto immediate = []() -> boost::asio::awaitable<void> { co_return; };
    check(queue.submit("A", first, [&](bool ok) { order.push_back(ok ? -1 : 1); }));
    started.get_future().wait();
    check(queue.active("A"));
    check(queue.submit("A", immediate, [&](bool ok) { order.push_back(ok ? 2 : -2); }));
    check(queue.submit("B", immediate, [&](bool ok) {
        order.push_back(ok ? 0 : -3);
        bFinished.set_value();
    }));
    check(bFinished.get_future().wait_for(2s) == std::future_status::ready);
    check(queue.submit("A", immediate, [&](bool ok) { order.push_back(ok ? 3 : -4); }));
    check(!queue.submit("C", immediate, [](bool) {}));
    release.set_value();
    queue.drain();
    check(order == std::vector<int>({0, 1, 2, 3}));
    check(!queue.active("A") && !queue.active("B"));
    check(!queue.submit("D", immediate, [](bool) {}));
}
