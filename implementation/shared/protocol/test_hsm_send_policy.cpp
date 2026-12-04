// SendFlushes: unreliable streams and a blow's reliable messages go now; other reliable traffic keeps Steam's batching.
#include "protocol/hsm_send_policy.h"
#include <cstdio>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;

static bool Flushes(MsgType t, bool reliable) {
    Writer w;
    w.header(t);
    return SendFlushes(w.buf.data(), w.buf.size(), reliable);
}

static void TestBlowsFlush() {
    for (MsgType t : {MsgType::HitClaim, MsgType::HitFx, MsgType::SeverClaim, MsgType::SeverNotice, MsgType::StuckBlade,
                      MsgType::RemoteWrite})
        CHECK(Flushes(t, true));
}

static void TestOtherReliableBatches() {
    for (MsgType t : {MsgType::BlobChunk, MsgType::PropLease, MsgType::PropCensus, MsgType::PaintFx, MsgType::MatchInfo,
                      MsgType::Chat, MsgType::Equip, MsgType::GrabState, MsgType::ObjectEvent})
        CHECK(!Flushes(t, true));
}

static void TestStreamsFlush() {
    for (MsgType t : {MsgType::Pose, MsgType::Vitals, MsgType::BodyState, MsgType::Input, MsgType::InputBatch, MsgType::Ping})
        CHECK(Flushes(t, false));
}

static bool Coalesces(MsgType t, bool reliable) {
    Writer w;
    w.header(t);
    return SendCoalesces(w.buf.data(), w.buf.size(), reliable);
}

static void TestCoalescing() {
    for (MsgType t : {MsgType::Pose, MsgType::Vitals, MsgType::BodyState, MsgType::GrabState, MsgType::Input, MsgType::InputBatch,
                      MsgType::RelayInput})
        CHECK(Coalesces(t, false) && !Coalesces(t, true));
    // A blow's unreliable copy, a knock and the pings leave at once; reliable traffic is never held.
    for (MsgType t : {MsgType::HitClaim, MsgType::RemoteWrite, MsgType::Ping, MsgType::Pong, MsgType::Voice, MsgType::SeverClaim})
        CHECK(!Coalesces(t, false) && !Coalesces(t, true));
    const std::vector<uint8_t> bad{0, 0, 0, 0};
    CHECK(!SendCoalesces(bad.data(), bad.size(), false));
    CHECK(!SendCoalesces(nullptr, 0, false));
}

static void TestMalformed() {
    const std::vector<uint8_t> bad{0, 0, 0, 0};
    CHECK(!SendFlushes(bad.data(), bad.size(), true));
    CHECK(!SendFlushes(nullptr, 0, true));
    CHECK(SendFlushes(nullptr, 0, false));
}

// Phase B: a tick's Pose/Vitals/BodyState for one peer leave as few Batches as fit; a lone one goes as itself.
static std::vector<uint8_t> Msg(MsgType t, size_t bytes) {
    Writer w; w.header(t);
    while (w.buf.size() < bytes) w.u8(uint8_t(w.buf.size()));
    return w.buf;
}

static void TestPackBatches() {
    CHECK(SendBatches(Msg(MsgType::Pose, 8).data(), 8, false) && SendBatches(Msg(MsgType::Vitals, 8).data(), 8, false));
    CHECK(SendBatches(Msg(MsgType::BodyState, 8).data(), 8, false) && !SendBatches(Msg(MsgType::Pose, 8).data(), 8, true));
    for (MsgType t : {MsgType::GrabState, MsgType::Input, MsgType::InputBatch, MsgType::Batch, MsgType::Ping})
        CHECK(!SendBatches(Msg(t, 8).data(), 8, false));
    CHECK(PackBatches({}).empty());
    {   // one message: itself, no wrapper
        auto out = PackBatches({Msg(MsgType::Pose, 200)});
        CHECK(out.size() == 1 && out[0] == Msg(MsgType::Pose, 200));
    }
    {   // five ~200 B poses: one Batch holding all, in order
        std::vector<std::vector<uint8_t>> in;
        for (int i = 0; i < 5; ++i) in.push_back(Msg(MsgType::Pose, 200 + size_t(i)));
        const auto copy = in;
        auto out = PackBatches(std::move(in));
        BatchMsg b;
        CHECK(out.size() == 1 && Decode(out[0].data(), out[0].size(), b) && b.items == copy);
        size_t sum = 0; for (const auto& m : copy) sum += m.size();
        CHECK(out[0].size() == kBatchHeader + 2 * copy.size() + sum);
    }
    {   // twelve 250 B poses: spill into further Batches under the byte limit; every item arrives once, in order
        std::vector<std::vector<uint8_t>> in;
        for (int i = 0; i < 12; ++i) in.push_back(Msg(MsgType::Pose, 250 + size_t(i)));
        const auto copy = in;
        auto out = PackBatches(std::move(in));
        std::vector<std::vector<uint8_t>> got;
        for (const auto& d : out) {
            CHECK(d.size() <= kMaxBatchBytes);
            MsgType t; CHECK(PeekType(d.data(), d.size(), t));
            BatchMsg b;
            if (t == MsgType::Batch) { CHECK(Decode(d.data(), d.size(), b)); for (auto& it : b.items) got.push_back(it); }
            else got.push_back(d);
        }
        CHECK(got == copy && out.size() >= 3);
    }
    {   // more than kMaxBatchItems small ones: the count limit spills too
        std::vector<std::vector<uint8_t>> in;
        for (size_t i = 0; i < kMaxBatchItems + 3; ++i) in.push_back(Msg(MsgType::Vitals, 20));
        auto out = PackBatches(std::move(in));
        BatchMsg b;
        CHECK(out.size() == 2 && Decode(out[0].data(), out[0].size(), b) && b.items.size() == kMaxBatchItems);
        CHECK(Decode(out[1].data(), out[1].size(), b) && b.items.size() == 3);
    }
    {   // one too big to share goes as itself between two Batches
        std::vector<std::vector<uint8_t>> in = {Msg(MsgType::Pose, 100), Msg(MsgType::Pose, 101), Msg(MsgType::BodyState, 1100),
                                                Msg(MsgType::Pose, 102), Msg(MsgType::Vitals, 50)};
        const auto copy = in;
        auto out = PackBatches(std::move(in));
        CHECK(out.size() == 3 && out[1] == copy[2]);
        BatchMsg b; CHECK(Decode(out[2].data(), out[2].size(), b) && b.items.size() == 2 && b.items[1] == copy[4]);
    }
}

int main() {
    TestBlowsFlush();
    TestOtherReliableBatches();
    TestStreamsFlush();
    TestMalformed();
    TestCoalescing();
    TestPackBatches();
    if (g_fail) { std::printf("test_hsm_send_policy: %d failures\n", g_fail); return 1; }
    std::printf("test_hsm_send_policy: ok\n");
    return 0;
}
