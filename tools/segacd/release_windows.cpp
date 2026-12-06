// Developer-side candidate index for the existing release byte classifier.
// Hash collisions only add candidates; Python always compares the exact bytes.
#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

static constexpr unsigned width = 16;
static constexpr uint64_t base = 257;
static constexpr size_t bloom_bits = size_t(1) << 29;
static constexpr uint64_t mix = UINT64_C(0x9e3779b97f4a7c15);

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

int main(int argc, char** argv) {
    try {
        if (argc != 4) throw std::runtime_error("usage: release-windows PAYLOAD_LIST INPUT_LIST OUTPUT");
        std::ifstream payloads(std::filesystem::u8path(argv[1]));
        std::ifstream inputs(std::filesystem::u8path(argv[2]));
        std::ofstream output(std::filesystem::u8path(argv[3]));
        if (!payloads || !inputs || !output) throw std::runtime_error("cannot open scan lists");
        std::vector<uint64_t> hashes;
        std::string path;
        while (std::getline(payloads, path)) {
            if (!path.empty() && path.back() == '\r') path.pop_back();
            windows(path, 1, [&](uint64_t h, auto, const auto& ring, auto) {
                if (useful(ring)) hashes.push_back(h);
            });
        }
        std::sort(hashes.begin(), hashes.end());
        hashes.erase(std::unique(hashes.begin(), hashes.end()), hashes.end());
        std::vector<unsigned char> bloom(bloom_bits / 8);
        auto bit = [](uint64_t h) { return size_t(h & (bloom_bits - 1)); };
        for (uint64_t h : hashes) {
            for (uint64_t v : {h, h * mix}) { size_t i = bit(v); bloom[i / 8] |= 1u << (i % 8); }
        }
        unsigned input = 0;
        constexpr char hex[] = "0123456789abcdef";
        while (std::getline(inputs, path)) {
            if (!path.empty() && path.back() == '\r') path.pop_back();
            for (unsigned group : {1u, 2u, 4u}) {
                windows(path, group, [&](uint64_t h, uint64_t at, const auto& ring, unsigned start) {
                    for (uint64_t v : {h, h * mix}) { size_t i = bit(v); if (!(bloom[i / 8] & (1u << (i % 8)))) return; }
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
        if (!payloads.eof() || !inputs.eof() || !output) throw std::runtime_error("scan list/output failed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "release windows: " << error.what() << '\n';
        return 1;
    }
}
