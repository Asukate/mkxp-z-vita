// c++ -std=c++17 -I src tests/test_tile_textures.cpp
#include "tile_textures.h"
#include <cassert>

int main() {
    using namespace canvas2d;
    std::vector<uint8_t> a(1276314, 42), b(a);
    assert(sameEncodedTiles(a,b.data(),b.size()));
    b.back() = 40;
    assert(!sameEncodedTiles(a,b.data(),b.size()));
    assert(!sameEncodedTiles(a,b.data(),b.size()-1));
    assert(!sameEncodedTiles({}, nullptr, 0));
    for (int first=0; first<3; ++first) {
        TileTextures t[3];
        assert(t[0].empty() && t[0].attributedBytes(99)==0);
        t[0].take({1,2,3,4,5});
        assert(!t[0].shared() && t[0].size()==5);
        t[1]=t[0]; t[2]=t[1];
        assert(t[0].shared() && t[2].data()==t[0].data());
        assert(t[0].attributedBytes(120)==40);
        t[first].reset();
        auto &next=t[(first+1)%3], &last=t[(first+2)%3];
        assert(next.shared() && next.attributedBytes(120)==60);
        next.reset();
        assert(!last.shared() && last.attributedBytes(120)==120 && last[3]==4);
        t[first].take({7,8});
        assert(last[1]==2 && t[first][1]==8);
        last.reset();
        assert(last.empty() && !t[first].shared());
    }
}
