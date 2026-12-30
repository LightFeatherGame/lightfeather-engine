#pragma once
#include "lightfeather_assets.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// ------------------------------------------------------------
// LightFeather Engine - content pipeline / asset bundles
// LFBP v1 bundle: little-endian header + CRC32C-checked entry table +
// raw payloads (LFRG / LFMH / LFV3 / original file bytes).
// Decoders/encoders are shared with AssetManager, so packed payloads
// are accepted by LoadMemory() without any re-encoding at runtime.
// ------------------------------------------------------------
namespace lightfeather {

inline constexpr const char* kBundleMagic = "LFBP";
inline constexpr uint16_t kBundleVersion = 1;
inline constexpr size_t kBundleHeaderSize = 12;
inline constexpr size_t kBundleRecordSize = 24;

struct BundleEntry {
    AssetType type = AssetType::Bytes;
    std::string key;
    std::vector<uint8_t> bytes;
    uint32_t crc32c = 0;

    void UpdateChecksum();
};

struct Bundle {
    std::vector<BundleEntry> entries;

    [[nodiscard]] bool Add(AssetType type, std::string key, std::vector<uint8_t> bytes);
    [[nodiscard]] const BundleEntry* Find(AssetType type, const std::string& key) const;
    [[nodiscard]] bool Verify(std::string* error = nullptr) const;
    [[nodiscard]] bool Save(const std::string& path, std::string* error = nullptr) const;
    [[nodiscard]] bool Load(const std::string& path, std::string* error = nullptr);
};

[[nodiscard]] std::vector<uint8_t> EncodeBundle(const Bundle& bundle);
[[nodiscard]] bool DecodeBundle(const void* data, size_t size, Bundle& out, std::string* error = nullptr);

// Pipeline converters. Return an empty vector on invalid input.
// Raw RGBA bytes are top-left row-major (2D) or slice-major z,y,x (3D).
std::vector<uint8_t> ConvertRawToTextureLfrg(const uint8_t* rgba, size_t rgbaBytes,
                                             int width, int height);
std::vector<uint8_t> ConvertRawToVolumeLfv3(const uint8_t* rgba, size_t rgbaBytes,
                                            int width, int height, int depth);
// Decodes PNG/JPG/BMP/TGA/WIC image or OBJ mesh and re-encodes it as LFRG/LFMH.
std::vector<uint8_t> ConvertImageToLfrg(const std::string& inputPath, std::string* error = nullptr);
std::vector<uint8_t> ConvertObjToLfmh(const std::string& inputPath, std::string* error = nullptr);

// Manifest line format: "key | type | source [| converter ...]"
//   type: bytes, texture, mesh, sound, data, volume, shader
//   converter: (omitted = copy raw file), "obj", "rgba2d W H", "rgba3d W H D",
//              "image" (PNG/JPG/BMP/TGA/WIC -> LFRG)
// Comments starting with '#' and empty lines are ignored.
struct ManifestItem {
    std::string key;
    AssetType type = AssetType::Bytes;
    std::string source;
    std::string converter;
};
[[nodiscard]] bool ParseManifest(const std::string& text, std::vector<ManifestItem>& out,
                   std::string* error = nullptr);
[[nodiscard]] bool ParseAssetType(const std::string& name, AssetType& out);
const char* AssetTypeName(AssetType type);
[[nodiscard]] std::string BundleExtension(AssetType type);

// Reads manifest + sources relative to the manifest directory and fills bundle.
[[nodiscard]] bool BuildBundleFromManifest(const std::string& manifestPath, Bundle& out,
                             std::string* error = nullptr);
// Extracts each payload into outDir using "<key><extension>". Returns false on failure.
[[nodiscard]] bool ExtractBundle(const Bundle& bundle, const std::string& outDir,
                   std::string* error = nullptr);

} // namespace lightfeather
