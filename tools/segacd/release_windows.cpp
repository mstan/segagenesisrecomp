// Developer-side candidate index for the existing release byte classifier.
// Hash collisions only add candidates; Python always compares the exact bytes.
//
// Memory is bounded independently of package size. The payload window hashes
// are split into K disjoint hash partitions. Each pass keeps one partition's
// exact sorted hash set (at most `partition_capacity` entries) and streams
// every input through it; its matches spill to a per-partition file. If a
// partition's distinct hashes still do not fit, K doubles and every pass restarts.
// The per-partition files are then merged into the original output order
// (input, byte group, offset). Every window hash belongs to exactly one
// partition, so the output equals that of one exact in-memory set.
// Bound: one hash vector of at most partition_capacity * 8 bytes (1 GiB)
// plus one stream buffer per partition during the merge; matches go to disk.
// Any allocation or I/O failure exits 1, which stops packaging.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <sys/resource.h>
#endif

// Diagnostic only: this process's peak memory in bytes, or 0 when unknown.
static unsigned long long peak_bytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS counters{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof counters))
        return counters.PeakPagefileUsage;
    return 0;
#else
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
    return (unsigned long long)usage.ru_maxrss;
#else
    return (unsigned long long)usage.ru_maxrss * 1024ull;
#endif
#endif
}

static constexpr unsigned width = 16;
static constexpr uint64_t base = 257;
static constexpr uint64_t mix = UINT64_C(0x9e3779b97f4a7c15);
#ifndef RELEASE_WINDOWS_PARTITION_CAPACITY
// 2^27 hashes = 1 GiB: the largest single allocation of the check.
#define RELEASE_WINDOWS_PARTITION_CAPACITY (size_t(1) << 27)
#endif
static constexpr size_t partition_capacity = RELEASE_WINDOWS_PARTITION_CAPACITY;
static_assert(partition_capacity >= 16, "partition capacity is too small");

template<class F> static void windows(const std::string& name, unsigned group, F emit) {
    std::ifstream file(std::filesystem::u8path(name), std::ios::binary);
    if (!file) throw std::runtime_error("cannot open scan input");
    std::array<unsigned char, width> ring{};
    std::array<char, 1 << 16> buffer{};
    uint64_t hash = 0, power = 1, position = 0;
    for (unsigned i = 0; i < width; ++i) power *= base;
    while (file) {
        file.read(buffer.data(), buffer.size());
        size_t count = size_t(file.gcount());
        for (size_t block = 0; block < count; block += group) {
            size_t n = std::min<size_t>(group, count - block);
            for (size_t k = 0; k < n; ++k) {
                unsigned char byte = static_cast<unsigned char>(buffer[block + n - 1 - k]);
                unsigned slot = unsigned(position % width);
                hash = hash * base + byte;
                if (position >= width) hash -= uint64_t(ring[slot]) * power;
                ring[slot] = byte;
                if (++position >= width) emit(hash, position - width, ring, unsigned(position % width));
            }
        }
    }
    if (!file.eof()) throw std::runtime_error("scan input read failed");
}

static bool useful(const std::array<unsigned char, width>& ring) {
    std::array<unsigned char, 4> distinct{};
    unsigned count = 0;
    for (unsigned char c : ring) {
        unsigned i = 0;
        while (i < count && distinct[i] != c) ++i;
        if (i == count) {
            distinct[count++] = c;
            if (count == distinct.size()) return true;
        }
    }
    return false;
}

static std::vector<std::string> read_list(const char* name) {
    std::ifstream list(std::filesystem::u8path(name));
    if (!list) throw std::runtime_error("cannot open scan lists");
    std::vector<std::string> paths;
    std::string path;
    while (std::getline(list, path)) {
        if (!path.empty() && path.back() == '\r') path.pop_back();
        paths.push_back(path);
    }
    if (!list.eof()) throw std::runtime_error("scan list/output failed");
    return paths;
}

static size_t partition_of(uint64_t h, size_t partitions) {
    return size_t(((h * mix) >> 32) % partitions);
}

struct Repartition {};

static void compact(std::vector<uint64_t>& hashes) {
    std::sort(hashes.begin(), hashes.end());
    hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
}

// One exact partition: its distinct payload hashes, then every input window
// in that partition, written in (input, group, offset) order.
static void scan_partition(const std::vector<std::string>& payloads, const std::vector<std::string>& inputs,
                           size_t partition, size_t partitions, std::vector<uint64_t>& hashes,
                           const std::filesystem::path& spill) {
    hashes.clear();
    for (const auto& path : payloads) {
        windows(path, 1, [&](uint64_t h, auto, const auto& ring, auto) {
            if (partition_of(h, partitions) != partition || !useful(ring)) return;
            if (hashes.size() == partition_capacity) {
                compact(hashes);
                // Duplicates are removed first; only distinct hashes force
                // more passes. Leave room so compaction does not repeat on
                // every new hash.
                if (hashes.size() > partition_capacity - partition_capacity / 8) throw Repartition{};
            }
            hashes.push_back(h);
        });
    }
    compact(hashes);
    std::ofstream output(spill, std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("cannot open scan spill");
    unsigned input = 0;
    constexpr char hex[] = "0123456789abcdef";
    for (const auto& path : inputs) {
        for (unsigned group : {1u, 2u, 4u}) {
            windows(path, group, [&](uint64_t h, uint64_t at, const auto& ring, unsigned start) {
                if (partition_of(h, partitions) != partition) return;
                if (!useful(ring) || !std::binary_search(hashes.begin(), hashes.end(), h)) return;
                // Do not deduplicate here: physical source offsets matter.
                output << input << ' ' << group << ' ' << at << ' ';
                for (unsigned j = 0; j < width; ++j) {
                    unsigned char c = ring[(start + j) % width];
                    output << hex[c >> 4] << hex[c & 15];
                }
                output << '\n';
            });
        }
        ++input;
    }
    output.flush();
    if (!output) throw std::runtime_error("scan spill write failed");
}

// K-way merge of the partition spills back into one ordered output.
static void merge(const std::vector<std::filesystem::path>& spills, std::ostream& output) {
    struct Head {
        std::unique_ptr<std::ifstream> stream;
        std::string line;
        std::tuple<unsigned long long, unsigned long long, unsigned long long> key;
        bool live = false;
    };
    std::vector<Head> heads(spills.size());
    auto advance = [](Head& head) {
        head.live = bool(std::getline(*head.stream, head.line));
        if (!head.live) {
            if (!head.stream->eof()) throw std::runtime_error("scan spill read failed");
            return;
        }
        unsigned long long input = 0, group = 0, at = 0;
        if (std::sscanf(head.line.c_str(), "%llu %llu %llu", &input, &group, &at) != 3)
            throw std::runtime_error("scan spill is malformed");
        head.key = {input, group, at};
    };
    for (size_t i = 0; i < spills.size(); ++i) {
        heads[i].stream = std::make_unique<std::ifstream>(spills[i], std::ios::binary);
        if (!*heads[i].stream) throw std::runtime_error("cannot reopen scan spill");
        advance(heads[i]);
    }
    for (;;) {
        Head* next = nullptr;
        for (auto& head : heads)
            if (head.live && (!next || head.key < next->key)) next = &head;
        if (!next) break;
        output << next->line << '\n';
        advance(*next);
    }
}

int main(int argc, char** argv) {
    const auto started = std::chrono::steady_clock::now();
    std::vector<std::filesystem::path> spills;
    auto remove_spills = [&]() {
        for (const auto& spill : spills) {
            std::error_code ignored;
            std::filesystem::remove(spill, ignored);
        }
        spills.clear();
    };
    try {
        if (argc != 4) throw std::runtime_error("usage: release-windows PAYLOAD_LIST INPUT_LIST OUTPUT");
        const auto payloads = read_list(argv[1]);
        const auto inputs = read_list(argv[2]);
        const auto output_path = std::filesystem::u8path(argv[3]);
        std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
        if (!output) throw std::runtime_error("cannot open scan lists");
        uint64_t useful_windows = 0;
        for (const auto& path : payloads) {
            windows(path, 1, [&](uint64_t, auto, const auto& ring, auto) { useful_windows += useful(ring); });
        }
        // Size the passes for the worst case (every window distinct) at half
        // capacity; a skewed partition still doubles the count and restarts.
        size_t partitions = size_t(std::max<uint64_t>(1, (useful_windows + partition_capacity / 2 - 1) /
                                                         (partition_capacity / 2)));
        std::vector<uint64_t> hashes;
        // A partition never holds more hashes than all payload windows, so
        // this one reservation is the largest allocation of the check.
        hashes.reserve(size_t(std::min<uint64_t>(partition_capacity, useful_windows)));
        for (bool complete = false; !complete;) {
            try {
                for (size_t partition = 0; partition < partitions; ++partition) {
                    auto spill = output_path;
                    spill += ".part" + std::to_string(partition);
                    spills.push_back(spill);
                    scan_partition(payloads, inputs, partition, partitions, hashes, spill);
                }
                complete = true;
            } catch (const Repartition&) {
                remove_spills();
                partitions *= 2;
            }
        }
        merge(spills, output);
        output.flush();
        if (!output) throw std::runtime_error("scan list/output failed");
        remove_spills();
        std::cerr << "release windows: " << useful_windows << " payload windows in " << partitions
                  << " exact partition pass(es); peak " << peak_bytes() << " bytes; "
                  << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count()
                  << " s\n";
        return 0;
    } catch (const std::exception& error) {
        remove_spills();
        std::cerr << "release windows: " << error.what() << '\n';
        return 1;
    }
}
