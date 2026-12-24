// A fixed-size snapshot shared by a normal writer and a fault-path reader. Writers and readers never wait: a busy
// snapshot is skipped. The lock-free atomic_flag is intentional here; the reader may be running from a vectored
// exception handler on a thread that cannot safely wait for another thread to release a lock.
#pragma once

#include <atomic>
#include <type_traits>

namespace hsm::util {

class TryLock {
public:
    TryLock() = default;
    TryLock(const TryLock&) = delete;
    TryLock& operator=(const TryLock&) = delete;

    bool try_lock() noexcept { return !flag_.test_and_set(std::memory_order_acquire); }
    void unlock() noexcept { flag_.clear(std::memory_order_release); }

private:
    std::atomic_flag flag_ = ATOMIC_FLAG_INIT;
};

// T is copied while the gate is held, so a reader cannot observe a partially published value. Keeping the value in the
// object (rather than returning a pointer) also makes it safe for a caller to release the gate before doing any logging.
template <typename T>
class TrySnapshot {
    static_assert(std::is_trivially_copyable_v<T>, "TrySnapshot values must be trivially copyable");

public:
    TrySnapshot() = default;
    TrySnapshot(const TrySnapshot&) = delete;
    TrySnapshot& operator=(const TrySnapshot&) = delete;

    bool TryPublish(const T& next) noexcept {
        if (!gate_.try_lock()) return false;
        value_ = next;
        gate_.unlock();
        return true;
    }

    bool TryRead(T& out) const noexcept {
        if (!gate_.try_lock()) return false;
        out = value_;
        gate_.unlock();
        return true;
    }

private:
    mutable TryLock gate_;
    T value_{};
};

}  // namespace hsm::util
