#include "match/hsm_mode_vote.h"
#include <cassert>

using namespace hsm;

int main() {
    LobbyLocal l;
    l.phase = LobbyPhase::InLobby;
    l.host = true;
    l.playerCount = 3;
    l.config.format = Format::FreeForAll;
    const auto modes = BuildLobbyScene(l).modes;
    ModeVote v;
    using Result = ModeVote::Result;
    assert(!v.Start(11, 1, {11}, 100, modes));
    assert(!v.Start(11, 1, {11, 11}, 100, modes));
    assert(!v.Start(99, 1, {11, 22}, 100, modes));
    assert(!v.Start(11, modes.size(), {11, 22}, 100, modes));
    assert(!v.Start(11, 0, {11, 22}, 100, modes));
    assert(v.Start(11, 1, {11, 22, 33}, 100, modes));
    assert(!v.Start(11, 1, {11, 22}, 101, modes));
    assert(v.view.yes == 1 && v.view.needed() == 2);
    const auto wire = v.view.Encode();
    auto read = ModeBallot::Read(wire, 11);
    assert(read.open() && read.Encode() == wire && !ModeBallot::Read(wire, 22).open());
    for (auto bad : {"", "0", "11:100:25:1:1:0:3:4", "11:100:1:1:99:0:3:4", "11:100:1:1:2:2:3:4"})
        assert(!ModeBallot::Read(bad, 11).open());
    assert(!ModeBallot::Read(wire + "x", 11).open());
    const std::string yes = read.Answer(true), no = read.Answer(false);
    assert(v.Tick(101, {{33, "garbage"}, {22, "1:y"}, {11, no}}) == Result::Open);
    assert(v.Tick(102, {{11, ""}, {33, ""}, {22, no}}) == Result::Open);
    assert(v.Tick(103, {{11, ""}, {33, yes}, {22, no}}) == Result::Passed);
    assert(v.Tick(104, {}) == Result::Passed);
    assert(v.Start(11, 1, {11, 22}, 200, modes));
    assert(v.Tick(201, {{11, ""}, {22, yes}}) == Result::Open); // old answer
    assert(v.Tick(202, {{11, ""}, {22, v.view.Answer(false)}}) == Result::Failed);
    assert(v.Start(11, 1, {11, 22}, 300, modes));
    assert(v.Tick(301, {{11, ""}, {33, v.view.Answer(true)}}) == Result::Cancelled);
    assert(v.Start(11, 1, {11, 22}, 400, modes));
    assert(v.Tick(30400, {{11, ""}, {22, v.view.Answer(true)}}) == Result::Expired);
    assert(v.Start(11, 1, {11, 22, 33}, 50000, modes));
    assert(v.Tick(50001, {{11, ""}, {22, yes}, {22, yes}}) == Result::Cancelled);
    assert(v.Start(11, 1, {11, 22}, 51000, modes));
    assert(v.Tick(51001, {{11, ""}, {22, v.view.Answer(true)}}) == Result::Passed);
    auto hidden = modes;
    hidden[1].shown = false;
    assert(!ModeVote::Available(1, hidden));
    hidden[1].shown = true;
    hidden[1].enabled = false;
    assert(!ModeVote::Available(1, hidden));
}
