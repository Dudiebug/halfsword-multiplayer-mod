#include "steam/hsm_license.h"
#include <cstdio>
using namespace hsm::steam;
#define CHECK(x) do { if (!(x)) { std::printf("failed line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    CHECK(CanPlay(2397300, true, true));
    CHECK(!CanPlay(0, true, true));
    CHECK(!CanPlay(2397300, false, true));
    CHECK(!CanPlay(2397300, true, false));
    License p;
    p.started = 100;
    p.Validate(0);
    CHECK(!p.verified);
    int calls = 0;
    auto begin = [&](const auto&) { ++calls; return true; };
    for (auto size : {0u, 1u, kTicketLimit + 1}) {
        License malformed;
        malformed.Receive(std::vector<uint8_t>(size, 0), begin);
        CHECK(malformed.failed && !malformed.begun && !malformed.Allowed());
    }
    CHECK(calls == 0);
    License refused;
    refused.Receive({2, 3}, [](const auto&) { return false; });
    refused.Receive({2, 3}, begin);
    CHECK(refused.failed && !refused.begun && calls == 0);
    p.Receive({1}, begin);
    CHECK(!p.begun && !p.Allowed());
    p.Receive({2, 3}, begin);
    p.Receive({2, 3}, begin);
    CHECK(p.begun && calls == 1);
    p.sent = true;
    CHECK(!p.Allowed());
    p.Expire(100 + kVerifyMs - 1);
    CHECK(!p.failed);
    License late = p;
    late.Expire(100 + kVerifyMs);
    late.Validate(0);
    CHECK(late.failed && !late.Allowed());
    License denied = p;
    denied.Validate(2);
    denied.Validate(0);
    CHECK(denied.failed && !denied.Allowed());
    p.acknowledged = p.sent = false;
    p.Validate(0);
    CHECK(!p.Allowed());
    p.sent = true;
    CHECK(!p.Allowed());
    p.acknowledged = true;
    p.Expire(100 + kVerifyMs);
    CHECK(p.Allowed());
    p.Validate(6);
    CHECK(!p.Allowed());
    return 0;
}
