// c++ -std=c++17 -O2 tests/test_event_list_cache.cpp -lz -o test
// ./test [path/to/data/Troops.json path/to/data/CommonEvents.json ...]
#include "../src/v8shim/event_list_cache.h"
#include <cassert>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>

using lazy_json::EventListCache;
static void verify(const std::string &name, const std::string &source,
                   const std::vector<double> &ranges, size_t budget) {
    EventListCache cache;
    auto data = reinterpret_cast<const uint8_t *>(source.data());
    auto then = std::chrono::steady_clock::now();
    assert(cache.populate(name, data, source.size(), ranges, budget));
    auto elapsed = std::chrono::steady_clock::now()-then;
    assert(cache.size() <= budget && cache.count() == ranges.size()/2);
    std::string out;
    // Reverse traversal, exact comparison, invalid name and range, and eviction.
    for (size_t i = ranges.size(); i; i -= 2) {
        size_t off = ranges[i-2], n = ranges[i-1];
        assert(cache.read(name.c_str(), off, n, out));
        assert(source.compare(off,n,out)==0);
        assert(!cache.read("different", off, n, out));
        assert(!cache.read(name.c_str(), off, n+1, out));
    }
    std::cout << name << " " << cache.count() << " slices passed, " << cache.size()
              << " bytes, " << std::chrono::duration<double,std::milli>(elapsed).count() << "ms\n";
    assert(!cache.populate(name, data, source.size(), ranges, cache.size()-1));
    assert(!cache.count() && !cache.size());
    assert(!cache.read(name.c_str(), ranges[0], ranges[1], out));
}

int main(int argc, char **argv) {
    verify("fixture", std::string(6000,'A') + std::string(100,'b'), {0,4096,5000,1100}, 1000);
    for (int i=1; i<argc; ++i) {
        std::string name = argv[i];
        std::ifstream f(name, std::ios::binary);
        assert(f);
        std::string s(std::istreambuf_iterator<char>{f}, {});
        std::vector<double> ranges;
        // Optional compact MV fixture. Match full arrays with quoted brackets.
        for (size_t pos=0; (pos=s.find("\"list\":[{\"code\"",pos))!=std::string::npos;) {
            auto off=pos+7;
            bool quoted=false;
            unsigned depth=0;
            pos=off;
            do {
                auto c=s.at(pos++);
                if (c=='\\' && quoted) ++pos;
                else if (c=='"') quoted=!quoted;
                else if (!quoted && c=='[') ++depth;
                else if (!quoted && c==']') --depth;
            } while(depth);
            if (pos-off>=1024) {
                ranges.push_back(off);
                ranges.push_back(pos-off);
            }
        }
        assert(!ranges.empty());
        verify(name,s,ranges,(name.find("Troops.json")!=std::string::npos ? 1536u : 1024u) << 10);
    }
}
