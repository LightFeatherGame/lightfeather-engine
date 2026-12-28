// LightFeather asset packing tool (LFBP v1).
// Usage:
//   lightfeather_pack build <manifest.txt> <output.lfbp>
//   lightfeather_pack verify <bundle.lfbp>
//   lightfeather_pack extract <bundle.lfbp> <out_dir>
//   lightfeather_pack convert <input> <output> <image|obj|rgba2d W H|rgba3d W H D>
#include "lightfeather_asset_bundle.h"
#include "lightfeather_data.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace lightfeather;

namespace {

bool WriteBytes(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "error: cannot create " << path << "\n";
        return false;
    }
    if (!bytes.empty() && !out.write(reinterpret_cast<const char*>(bytes.data()),
                                     static_cast<std::streamsize>(bytes.size()))) {
        std::cerr << "error: cannot write " << path << "\n";
        return false;
    }
    return true;
}

bool ParseInt(const std::string& s, int& out) {
    if (s.empty()) return false;
    long v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
        if (v > 1000000) return false;
    }
    if (v <= 0) return false;
    out = static_cast<int>(v);
    return true;
}

void PrintUsage() {
    std::cout << "LightFeather asset packer\n"
              << "  build <manifest.txt> <output.lfbp>\n"
              << "  verify <bundle.lfbp>\n"
              << "  extract <bundle.lfbp> <out_dir>\n"
              << "  convert <input> <output> <image|obj|rgba2d W H|rgba3d W H D>\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        PrintUsage();
        return 1;
    }
    const std::string cmd = argv[1];
    std::string error;

    if (cmd == "build" && argc == 4) {
        Bundle bundle;
        if (!BuildBundleFromManifest(argv[2], bundle, &error)) {
            std::cerr << "error: " << error << "\n";
            return 2;
        }
        if (!bundle.Save(argv[3], &error)) {
            std::cerr << "error: " << error << "\n";
            return 3;
        }
        std::cout << "packed " << bundle.entries.size() << " entries into " << argv[3] << "\n";
        return 0;
    }
    if (cmd == "verify" && argc == 3) {
        Bundle bundle;
        if (!bundle.Load(argv[2], &error)) {
            std::cerr << "error: " << error << "\n";
            return 2;
        }
        std::cout << "LFBP ok: " << bundle.entries.size() << " entries\n";
        for (const BundleEntry& e : bundle.entries) {
            std::cout << "  " << AssetTypeName(e.type) << " | " << e.key
                      << " | " << e.bytes.size() << " bytes | crc32c " << e.crc32c << "\n";
        }
        return 0;
    }
    if (cmd == "extract" && argc == 4) {
        Bundle bundle;
        if (!bundle.Load(argv[2], &error)) {
            std::cerr << "error: " << error << "\n";
            return 2;
        }
        if (!ExtractBundle(bundle, argv[3], &error)) {
            std::cerr << "error: " << error << "\n";
            return 3;
        }
        std::cout << "extracted " << bundle.entries.size() << " files into " << argv[3] << "\n";
        return 0;
    }
    if (cmd == "convert" && argc >= 5) {
        const std::string input = argv[2];
        const std::string output = argv[3];
        const std::string conv = argv[4];
        std::vector<uint8_t> payload;
        if (conv == "image" && argc == 5) {
            payload = ConvertImageToLfrg(input, &error);
        } else if (conv == "obj" && argc == 5) {
            payload = ConvertObjToLfmh(input, &error);
        } else if (conv == "rgba2d" && argc == 7) {
            int w = 0, h = 0;
            if (!ParseInt(argv[5], w) || !ParseInt(argv[6], h)) {
                std::cerr << "error: expected positive width and height\n";
                return 1;
            }
            std::ifstream file(input, std::ios::binary);
            std::vector<uint8_t> raw((std::istreambuf_iterator<char>(file)),
                                     std::istreambuf_iterator<char>());
            payload = ConvertRawToTextureLfrg(raw.data(), raw.size(), w, h);
            if (payload.empty()) error = "invalid raw RGBA2D payload or dimensions";
        } else if (conv == "rgba3d" && argc == 8) {
            int w = 0, h = 0, d = 0;
            if (!ParseInt(argv[5], w) || !ParseInt(argv[6], h) || !ParseInt(argv[7], d)) {
                std::cerr << "error: expected positive width, height and depth\n";
                return 1;
            }
            std::ifstream file(input, std::ios::binary);
            std::vector<uint8_t> raw((std::istreambuf_iterator<char>(file)),
                                     std::istreambuf_iterator<char>());
            payload = ConvertRawToVolumeLfv3(raw.data(), raw.size(), w, h, d);
            if (payload.empty()) error = "invalid raw RGBA3D payload or dimensions";
        } else {
            PrintUsage();
            return 1;
        }
        if (payload.empty()) {
            std::cerr << "error: " << (error.empty() ? "conversion failed" : error) << "\n";
            return 2;
        }
        if (!WriteBytes(output, payload)) return 3;
        std::cout << "wrote " << payload.size() << " bytes to " << output << "\n";
        return 0;
    }

    PrintUsage();
    return 1;
}
