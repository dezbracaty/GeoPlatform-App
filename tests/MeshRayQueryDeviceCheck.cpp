#include <MeshRayQuery.hpp>

#include <atomic>
#include <cmath>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

namespace {
constexpr std::size_t count = 700;

bool build(MeshRayQuery& query, std::size_t index) {
    const float z = static_cast<float>(index);
    return query.build({{0, 0, z}, {2, 0, z}, {0, 2, z}},
                       {{-1, 0, 1}, {0, 1, 2}});
}

bool hits(const MeshRayQuery& query, std::size_t index) {
    const float z = static_cast<float>(index);
    const auto hit = query.firstHit({0.25f, 0.25f, z + 2}, {0, 0, -1});
    const auto miss = query.firstHit({3, 3, z + 2}, {0, 0, -1});
    return hit.valid && hit.facetId == 1 && std::abs(hit.distance - 2) < 1e-5f &&
        std::abs(hit.position.z() - z) < 1e-5f && !miss.valid &&
        std::abs(query.firstHitBelow({0.25, 0.25}, z + 2, -1) - z) < 1e-5f;
}

bool exercise() {
    std::vector<std::unique_ptr<MeshRayQuery>> queries(count);
    std::atomic_bool valid{true};
    std::vector<std::thread> workers;
    for (std::size_t worker = 0; worker < 8; ++worker) {
        workers.emplace_back([&, worker] {
            for (std::size_t i = worker; i < count; i += 8) {
                queries[i] = std::make_unique<MeshRayQuery>();
                if (!queries[i]->isAvailable() || !build(*queries[i], i) || !hits(*queries[i], i))
                    valid.store(false);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    if (!valid) return false;
    // Releasing one scene and its shared buffers must not affect any survivor.
    queries[0].reset();
    for (std::size_t i = 1; i < count; ++i)
        if (!hits(*queries[i], i)) return false;
    queries[1]->clear();
    if (queries[1]->firstHit({0.25f, 0.25f, 3}, {0, 0, -1}).valid ||
        !build(*queries[1], 1) || !hits(*queries[1], 1)) return false;
    return true;
}
}

int main() {
    // Each round drops all consumers before concurrent first acquisition again.
    for (int round = 0; round < 3; ++round) {
        if (!exercise()) {
            std::cerr << "Independent Embree scenes failed in round " << round << '\n';
            return 1;
        }
    }
    std::cout << "PASS 700 concurrent independent scenes, source facet IDs, distinct hits/misses, "
                 "early scene destruction, clear/rebuild, and recreation after all consumers release\n";
}
