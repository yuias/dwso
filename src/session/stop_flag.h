#ifndef DWSO_SESSION_STOP_FLAG_H_
#define DWSO_SESSION_STOP_FLAG_H_

#include <asio/awaitable.hpp>
#include <type_traits>
#include <utility>

// Whether the controller has stopped, after which no coroutine of it may use the engine or call back.

namespace dwso {

// Thrown where a coroutine of the session resumes after the stop.
struct Stopped {};

// Of the engine thread, which alone sets and reads it. It outlives the coroutines that ask it.
class StopFlag {
public:
    void set() { set_ = true; }
    bool isSet() const { return set_; }

    // The result of `wait`, unless the controller stopped while it was waited for. Every wait of a coroutine of the
    // session goes through here.
    template <class T>
    asio::awaitable<T> after(asio::awaitable<T> wait) const {
        if constexpr (std::is_void_v<T>) {
            co_await std::move(wait);
            if (set_) throw Stopped{};
        } else {
            T result = co_await std::move(wait);
            if (set_) throw Stopped{};
            co_return result;
        }
    }

private:
    bool set_ = false;
};

}  // namespace dwso

#endif  // DWSO_SESSION_STOP_FLAG_H_
