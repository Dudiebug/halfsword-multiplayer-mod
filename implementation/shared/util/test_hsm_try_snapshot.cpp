// TrySnapshot is used by crash logging: publication and reads must never wait, and a reader must get a complete value
// or no value at all when a writer is in its critical section.
#include "util/hsm_try_snapshot.h"
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

struct Sample {
    uint64_t sequence = 0;
    char text[96] = {};
};

static bool WholeSample(const Sample& sample) {
    if (sample.sequence == 0) return sample.text[0] == 0;
    const char expected = char('A' + (sample.sequence % 26));
    for (int i = 0; i + 1 < int(sizeof sample.text); ++i) if (sample.text[i] != expected) return false;
    return sample.text[sizeof sample.text - 1] == 0;
}

static void TestBusyGateIsSkipped() {
    hsm::util::TryLock gate;
    CHECK(gate.try_lock());
    // This is the interrupted-writer state: a reader gets an immediate miss rather than waiting behind the writer.
    CHECK(!gate.try_lock());
    gate.unlock();
    CHECK(gate.try_lock());
    gate.unlock();
}

static void TestConcurrentSnapshots() {
    hsm::util::TrySnapshot<Sample> snapshot;
    std::atomic<bool> running{true};
    std::atomic<int> bad{0};
    std::thread writer([&] {
        for (uint64_t seq = 1; seq <= 20000; ++seq) {
            Sample next;
            next.sequence = seq;
            std::memset(next.text, int('A' + (seq % 26)), sizeof next.text - 1);
            next.text[sizeof next.text - 1] = 0;
            // A busy reader/writer is deliberately dropped; the caller retries on its next normal update.
            (void)snapshot.TryPublish(next);
        }
        running.store(false, std::memory_order_release);
    });
    std::thread reader([&] {
        while (running.load(std::memory_order_acquire)) {
            Sample got;
            if (snapshot.TryRead(got) && !WholeSample(got)) bad.fetch_add(1, std::memory_order_relaxed);
        }
    });
    writer.join();
    reader.join();
    CHECK(bad.load(std::memory_order_relaxed) == 0);
}

static void TestReadAfterPublish() {
    hsm::util::TrySnapshot<Sample> snapshot;
    Sample source;
    source.sequence = 7;
    std::memset(source.text, 'H', sizeof source.text - 1);
    source.text[sizeof source.text - 1] = 0;
    CHECK(snapshot.TryPublish(source));
    Sample got;
    CHECK(snapshot.TryRead(got));
    CHECK(got.sequence == source.sequence && std::strcmp(got.text, source.text) == 0);
}

int main() {
    TestBusyGateIsSkipped();
    TestConcurrentSnapshots();
    TestReadAfterPublish();
    if (g_fail) { std::printf("test_hsm_try_snapshot: %d failures\n", g_fail); return 1; }
    std::printf("test_hsm_try_snapshot: ok\n");
    return 0;
}
