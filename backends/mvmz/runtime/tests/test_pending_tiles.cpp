// Standalone host check: c++ -std=c++17 tests/test_pending_tiles.cpp
#include "../src/pending_tiles.h"
#include <cassert>
#include <limits>

int main() {
    using namespace canvas2d;
    using Bytes = std::vector<uint8_t>;
    using Tiles = std::vector<PrepackedTile>;
    PendingTiles queue;
    const size_t room = 30u << 20;
    const Bytes ref{9, 7, 6}, other{9, 7, 5};
    Bytes a = ref, b = other, d = ref;
    Tiles first(15), second(15), spare(15);
    first[0].packed16 = {1, 2, 3};
    const auto ptr = first[0].packed16.data();
    assert(queue.hold(2074, 1382, first, a, 7, room));
    assert(first.empty() && a.empty());
    assert(!queue.hold(2074, 1382, spare, d, 8, room));
    assert(!spare.empty() && d == ref);
    assert(queue.take(2074, 1382, other, 8).empty());
    assert(queue.take(2074, 1381, ref, 8).empty());
    assert(queue.hold(2074, 1382, second, b, 8, room));
    assert(!queue.hold(2074, 1381, spare, d, 9, room));
    auto hit = queue.take(2074, 1382, ref, 18);
    assert(hit.size() == 15 && hit[0].packed16.data() == ptr);
    assert(queue.take(2074, 1382, ref, 18).empty());
    assert(queue.take(2074, 1382, other, 20).empty());
    assert(queue.hold(2074, 1382, hit, d, UINT32_MAX - 5, room));
    assert(!queue.take(2074, 1382, ref, 1).empty());
    d = ref;
    assert(!queue.hold(2074, 1382, spare, d, 22, (24u << 20) - 1));
    spare[0].packed16.reserve(7u << 20);
    assert(!queue.hold(2074, 1382, spare, d, 23, room));
    assert(!spare.empty() && d == ref);
}
