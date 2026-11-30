// port_distance_core.hpp: RunLoop against the loop written out step by step on random worlds at the game's offsets
// (ties, negative zones, a port in the target's own sea province, ids outside the province array), and, with
// BELLOWS_PORT_DISTANCE_CORPUS, against the game's own results: a corpus the lab writes by running the block
// 0x2D29A8..0x2D2A54 under a CPU emulator (eu4-engine-lab scripts/port_distance_loop_corpus.py --out). Without the
// variable (CI) that part is skipped.
#include "../src/modules/port_distance_core.hpp"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace sb::portdist;

namespace {

constexpr std::int32_t kMinStart = 0x3B9AC618;

template <class T>
void Put(unsigned char* base, std::size_t offset, T value) {
    std::memcpy(base + offset, &value, sizeof value);
}

struct World {
    std::vector<unsigned char> map = std::vector<unsigned char>(0x1800);
    std::vector<unsigned char> provinces, records, target = std::vector<unsigned char>(0x40);
    std::vector<std::int32_t> matrix;
    std::vector<std::unique_ptr<unsigned char[]>> objects;
    std::vector<const void*> ports;

    World(std::size_t count, std::int32_t zones)
        : provinces(count * kProvinceStride), records(count * kRecordStride + 8),
          matrix(static_cast<std::size_t>(zones) * static_cast<std::size_t>(zones) + 1) {
        Put(map.data(), kMapRecords, records.data());
        Put(map.data(), kMapProvinces, provinces.data());
        Put(map.data(), kMapProvinces + 8, provinces.data() + provinces.size());
        Put(map.data(), kMapZoneCount, zones);
        Put(map.data(), kMapZoneMatrix, matrix.data());
    }
    void ProvinceId(std::size_t index, std::uint32_t id) { Put(provinces.data(), index * kProvinceStride + kProvinceId, id); }
    void Zone(std::size_t record, std::int32_t zone) { Put(records.data(), record * kRecordStride + kRecordZone, zone); }
    void Target(std::uint32_t id) { Put(target.data(), kProvinceId, id); }
    void Port(std::uint32_t answer, std::int32_t sea) {
        auto obj = std::make_unique<unsigned char[]>(0x40);
        auto a = std::make_unique<unsigned char[]>(0x1B0);
        std::memset(obj.get(), 0, 0x40);
        std::memset(a.get(), 0, 0x1B0);
        Put(obj.get(), kPortId, answer);
        Put(obj.get(), kPortProvince, a.get());
        Put(a.get(), kSeaId, sea);
        ports.push_back(obj.get());
        objects.push_back(std::move(obj));
        objects.push_back(std::move(a));
    }
};

// The block, one instruction group at a time.
std::optional<std::uint32_t> Reference(const World& w, std::int32_t none, std::uint32_t slot) {
    std::int32_t minimum = kMinStart;
    std::uint32_t answer = slot;
    const std::size_t count = w.provinces.size() / kProvinceStride;
    std::int32_t zones;
    std::memcpy(&zones, w.map.data() + kMapZoneCount, 4);
    for (const void* port : w.ports) {
        const auto* a = At<const unsigned char*>(port, kPortProvince);
        const std::int32_t sea = At<std::int32_t>(a, kSeaId);
        if (sea < 0 || static_cast<std::size_t>(sea) >= count) return std::nullopt;
        const std::uint32_t b = At<std::uint32_t>(w.provinces.data(), static_cast<std::size_t>(sea) * kProvinceStride + kProvinceId);
        const std::uint32_t t = At<std::uint32_t>(w.target.data(), kProvinceId);
        std::int32_t d = none;
        if (b != t) {
            const std::int32_t zt = At<std::int32_t>(w.records.data(), t * kRecordStride + kRecordZone);
            const std::int32_t zb = At<std::int32_t>(w.records.data(), b * kRecordStride + kRecordZone);
            if (zt >= 0 && zb >= 0) d = w.matrix[static_cast<std::size_t>(zb * zones + zt)];
        }
        if (d < minimum) {
            answer = At<std::uint32_t>(port, kPortId);
            minimum = d;
        }
    }
    return answer;
}

std::optional<std::uint32_t> Run(const World& w, std::int32_t none, std::uint32_t slot) {
    LoopResult r;
    if (!RunLoop(w.map.data(), w.ports.data(), w.ports.data() + w.ports.size(), w.target.data(), none, kMinStart, slot, r))
        return std::nullopt;
    assert(r.ports == w.ports.size());
    return r.answer;
}

void TestRandom() {
    std::mt19937 rng(2026);
    std::size_t cases = 0, refused = 0;
    for (int round = 0; round < 5000; ++round) {
        const std::size_t count = 1 + rng() % 200;
        const auto zones = static_cast<std::int32_t>(1 + rng() % 40);
        World w(count, zones);
        for (std::size_t i = 0; i < count; ++i) {
            w.ProvinceId(i, rng() % 10 == 0 ? static_cast<std::uint32_t>(rng() % count) : static_cast<std::uint32_t>(i));
            w.Zone(i, rng() % 8 == 0 ? -1 : static_cast<std::int32_t>(rng() % zones));
        }
        const bool ties = rng() % 3 == 0;
        for (auto& cell : w.matrix) cell = ties ? static_cast<std::int32_t>(rng() % 3) : static_cast<std::int32_t>(rng() % 10000) - 50;
        const auto target = static_cast<std::uint32_t>(rng() % count);
        w.Target(target);
        const std::size_t ports = 1 + rng() % 40;
        for (std::size_t k = 0; k < ports; ++k) {
            std::int32_t sea = static_cast<std::int32_t>(rng() % count);
            if (rng() % 10 == 0) sea = static_cast<std::int32_t>(target);
            if (rng() % 80 == 0) sea = rng() % 2 ? -1 : static_cast<std::int32_t>(count);
            w.Port(1 + rng() % 5000, sea);
        }
        const std::int32_t none = rng() % 4 == 0 ? static_cast<std::int32_t>(rng()) : 0;
        const auto slot = static_cast<std::uint32_t>(none);
        const auto want = Reference(w, none, slot);
        const auto got = Run(w, none, slot);
        assert(want.has_value() == got.has_value());
        if (want) assert(*want == *got);
        else ++refused;
        ++cases;
    }
    std::printf("random: %zu worlds, %zu left to the game, 0 differences\n", cases, refused);
}

std::vector<std::uint32_t> Hex(const std::string& csv) {
    std::vector<std::uint32_t> out;
    std::istringstream s(csv);
    std::string item;
    while (std::getline(s, item, ',')) out.push_back(static_cast<std::uint32_t>(std::stoul(item, nullptr, 16)));
    return out;
}

void TestCorpus(const char* path) {
    std::ifstream in(path);
    assert(in);
    std::size_t cases = 0, refused = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < 2 || line[0] != 'C') continue;
        std::istringstream s(line.substr(2));
        std::size_t count;
        std::int32_t zones;
        std::uint32_t target, r12, slot;
        std::string ids, zoneList, matrix, ports, eq, result;
        s >> std::dec >> count >> zones >> target >> std::hex >> r12 >> slot >> ids >> zoneList >> matrix >> ports >> eq >> result;
        World w(count, zones);
        const auto b = Hex(ids), z = Hex(zoneList), m = Hex(matrix);
        assert(b.size() == count && z.size() == count && m.size() == static_cast<std::size_t>(zones) * zones);
        for (std::size_t i = 0; i < count; ++i) {
            w.ProvinceId(i, b[i]);
            w.Zone(i, static_cast<std::int32_t>(z[i]));
        }
        for (std::size_t i = 0; i < m.size(); ++i) w.matrix[i] = static_cast<std::int32_t>(m[i]);
        w.Target(target);
        std::istringstream ps(ports);
        std::string port;
        while (std::getline(ps, port, ',')) {
            const auto colon = port.find(':');
            w.Port(static_cast<std::uint32_t>(std::stoul(port.substr(0, colon), nullptr, 16)),
                   static_cast<std::int32_t>(std::stoul(port.substr(colon + 1), nullptr, 16)));
        }
        const auto got = Run(w, static_cast<std::int32_t>(r12), slot);
        ++cases;
        if (result == "-") {
            assert(!got);
            ++refused;
            continue;
        }
        assert(got);
        const auto answer = static_cast<std::uint32_t>(std::stoul(result, nullptr, 16));
        if (*got != answer) {
            std::fprintf(stderr, "difference: %s\n", line.substr(0, 200).c_str());
            assert(false);
        }
    }
    std::printf("corpus: %zu cases, %zu left to the game, 0 differences\n", cases, refused);
}

}  // namespace

int main() {
    TestRandom();
    if (const char* corpus = std::getenv("BELLOWS_PORT_DISTANCE_CORPUS")) {
        try {
            TestCorpus(corpus);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "corpus: %s\n", e.what());
            return 1;
        }
    } else {
        std::printf("corpus: skipped (BELLOWS_PORT_DISTANCE_CORPUS not set)\n");
    }
    return 0;
}
