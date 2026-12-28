#include "lightfeather_asset_bundle.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace lightfeather {
namespace {

void WriteU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void WriteU32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
}

void WriteU64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
}

uint16_t ReadU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t ReadU32(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(p[i]) << (i * 8);
    return v;
}

uint64_t ReadU64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (i * 8);
    return v;
}

std::string Trim(const std::string& s) {
    size_t first = 0;
    while (first < s.size() && std::isspace(static_cast<unsigned char>(s[first]))) ++first;
    size_t last = s.size();
    while (last > first && std::isspace(static_cast<unsigned char>(s[last - 1]))) --last;
    return s.substr(first, last - first);
}

std::vector<std::string> Split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) { out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    out.push_back(cur);
    return out;
}

bool ReadFileBytes(const std::string& path, std::vector<uint8_t>& out, std::string* error) {
    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file) {
        if (error) *error = "cannot open file: " + path;
        return false;
    }
    file.seekg(0, std::ios::end);
    const auto size = file.tellg();
    if (size < 0) {
        if (error) *error = "cannot determine size: " + path;
        return false;
    }
    out.resize(static_cast<size_t>(size));
    file.seekg(0, std::ios::beg);
    if (size > 0 && !file.read(reinterpret_cast<char*>(out.data()), size)) {
        if (error) *error = "cannot read file: " + path;
        return false;
    }
    return true;
}

bool WriteFileBytes(const std::string& path, const uint8_t* data, size_t size,
                    std::string* error) {
    std::ofstream file(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!file) {
        if (error) *error = "cannot create file: " + path;
        return false;
    }
    if (size > 0 && !file.write(reinterpret_cast<const char*>(data),
                                static_cast<std::streamsize>(size))) {
        if (error) *error = "cannot write file: " + path;
        return false;
    }
    return true;
}

std::string Lower(const std::string& s) {
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool IsValidBundleKey(const std::string& key) {
    if (key.empty() || key.size() > 4096) return false;
    for (char c : key) {
        if (c == '/' || c == '\\' || c == '\0' || c == ':' ||
            static_cast<unsigned char>(c) < 32) return false;
    }
    return true;
}

bool ParsePositiveInt(const std::string& s, int& out) {
    if (s.empty()) return false;
    long value = 0;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        value = value * 10 + (c - '0');
        if (value > 1000000) return false;
    }
    if (value <= 0) return false;
    out = static_cast<int>(value);
    return true;
}

} // namespace

void BundleEntry::UpdateChecksum() {
    crc32c = DataStore::Crc32c(bytes.data(), bytes.size());
}

bool Bundle::Add(AssetType type, std::string key, std::vector<uint8_t> bytes) {
    if (!IsValidBundleKey(key) || static_cast<uint8_t>(type) >=
        static_cast<uint8_t>(AssetType::Count)) return false;
    if (Find(type, key)) return false;
    BundleEntry entry;
    entry.type = type;
    entry.key = std::move(key);
    entry.bytes = std::move(bytes);
    entry.UpdateChecksum();
    entries.push_back(std::move(entry));
    return true;
}

const BundleEntry* Bundle::Find(AssetType type, const std::string& key) const {
    for (const BundleEntry& e : entries) {
        if (e.type == type && e.key == key) return &e;
    }
    return nullptr;
}

bool Bundle::Verify(std::string* error) const {
    if (entries.size() > std::numeric_limits<uint16_t>::max()) {
        if (error) *error = "too many bundle entries";
        return false;
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        const BundleEntry& e = entries[i];
        if (!IsValidBundleKey(e.key) ||
            e.crc32c != DataStore::Crc32c(e.bytes.data(), e.bytes.size())) {
            if (error) *error = "entry checksum or key invalid: " + e.key;
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (entries[j].type == e.type && entries[j].key == e.key) {
                if (error) *error = "duplicate bundle entry: " + e.key;
                return false;
            }
        }
    }
    return true;
}

std::vector<uint8_t> EncodeBundle(const Bundle& bundle) {
    if (!bundle.Verify()) return {};
    const size_t count = bundle.entries.size();
    size_t tableSize = 0;
    for (const BundleEntry& e : bundle.entries) tableSize += kBundleRecordSize + e.key.size();
    size_t payloadOffset = kBundleHeaderSize + tableSize;
    std::vector<uint8_t> out;
    out.resize(payloadOffset);
    std::memcpy(out.data(), kBundleMagic, 4);
    WriteU16(out.data() + 4, kBundleVersion);
    WriteU16(out.data() + 6, static_cast<uint16_t>(count));
    WriteU32(out.data() + 8, 0);

    size_t cursor = kBundleHeaderSize;
    for (const BundleEntry& e : bundle.entries) {
        uint8_t* rec = out.data() + cursor;
        rec[0] = static_cast<uint8_t>(e.type);
        WriteU16(rec + 1, static_cast<uint16_t>(e.key.size()));
        rec[3] = 0;
        WriteU64(rec + 4, static_cast<uint64_t>(payloadOffset));
        WriteU64(rec + 12, static_cast<uint64_t>(e.bytes.size()));
        WriteU32(rec + 20, e.crc32c);
        std::memcpy(rec + kBundleRecordSize, e.key.data(), e.key.size());
        cursor += kBundleRecordSize + e.key.size();

        out.resize(payloadOffset + e.bytes.size());
        if (!e.bytes.empty()) std::memcpy(out.data() + payloadOffset, e.bytes.data(), e.bytes.size());
        payloadOffset += e.bytes.size();
    }
    const uint32_t crc = DataStore::Crc32c(
        out.data() + kBundleHeaderSize, tableSize,
        DataStore::Crc32c(out.data(), 8));
    WriteU32(out.data() + 8, crc);
    return out;
}

bool DecodeBundle(const void* data, size_t size, Bundle& out, std::string* error) {
    out = Bundle{};
    if (!data || size < kBundleHeaderSize) {
        if (error) *error = "truncated LFBP header";
        return false;
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    if (std::memcmp(bytes, kBundleMagic, 4) != 0) {
        if (error) *error = "invalid LFBP magic";
        return false;
    }
    const uint16_t version = ReadU16(bytes + 4);
    if (version != kBundleVersion) {
        if (error) *error = "unsupported LFBP version";
        return false;
    }
    const uint16_t count = ReadU16(bytes + 6);
    const uint32_t headerCrc = ReadU32(bytes + 8);
    size_t cursor = kBundleHeaderSize;
    struct Record {
        AssetType type;
        std::string key;
        uint64_t offset;
        uint64_t payloadSize;
        uint32_t crc;
    };
    std::vector<Record> records;
    records.reserve(count);
    for (uint16_t i = 0; i < count; ++i) {
        if (cursor + kBundleRecordSize > size) {
            if (error) *error = "truncated LFBP entry table";
            return false;
        }
        const uint8_t* rec = bytes + cursor;
        const uint8_t type = rec[0];
        const uint16_t keyLen = ReadU16(rec + 1);
        const uint64_t offset = ReadU64(rec + 4);
        const uint64_t payloadSize = ReadU64(rec + 12);
        const uint32_t crc = ReadU32(rec + 20);
        cursor += kBundleRecordSize;
        if (keyLen == 0 || cursor + keyLen > size) {
            if (error) *error = "invalid LFBP entry key length";
            return false;
        }
        if (type >= static_cast<uint8_t>(AssetType::Count)) {
            if (error) *error = "invalid LFBP asset type";
            return false;
        }
        std::string key(reinterpret_cast<const char*>(bytes + cursor), keyLen);
        cursor += keyLen;
        records.push_back(Record{ static_cast<AssetType>(type), std::move(key),
                                  offset, payloadSize, crc });
    }
    const uint32_t expectedCrc = DataStore::Crc32c(
        bytes + kBundleHeaderSize, cursor - kBundleHeaderSize,
        DataStore::Crc32c(bytes, 8));
    if (expectedCrc != headerCrc) {
        if (error) *error = "LFBP header checksum mismatch";
        return false;
    }
    for (const Record& r : records) {
        if (r.offset < cursor || r.offset > size || r.payloadSize > size - r.offset) {
            if (error) *error = "LFBP payload outside file: " + r.key;
            return false;
        }
        BundleEntry entry;
        entry.type = r.type;
        entry.key = r.key;
        entry.crc32c = r.crc;
        entry.bytes.assign(bytes + r.offset, bytes + r.offset + static_cast<size_t>(r.payloadSize));
        if (DataStore::Crc32c(entry.bytes.data(), entry.bytes.size()) != r.crc) {
            if (error) *error = "LFBP payload checksum mismatch: " + r.key;
            return false;
        }
        if (!out.Add(entry.type, std::move(entry.key), std::move(entry.bytes))) {
            if (error) *error = "duplicate or invalid LFBP entry";
            return false;
        }
    }
    return true;
}

bool Bundle::Save(const std::string& path, std::string* error) const {
    const std::vector<uint8_t> data = EncodeBundle(*this);
    if (data.empty()) {
        if (error) *error = "cannot encode bundle (invalid entries)";
        return false;
    }
    return WriteFileBytes(path, data.data(), data.size(), error);
}

bool Bundle::Load(const std::string& path, std::string* error) {
    std::vector<uint8_t> data;
    if (!ReadFileBytes(path, data, error)) return false;
    return DecodeBundle(data.data(), data.size(), *this, error);
}

std::vector<uint8_t> ConvertRawToTextureLfrg(const uint8_t* rgba, size_t rgbaBytes,
                                             int width, int height) {
    if (!rgba || width < 1 || height < 1 || width > 16384 || height > 16384) return {};
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (rgbaBytes != expected) return {};
    return AssetManager::EncodeTextureRGBA(width, height, rgba);
}

std::vector<uint8_t> ConvertRawToVolumeLfv3(const uint8_t* rgba, size_t rgbaBytes,
                                            int width, int height, int depth) {
    if (!rgba || width < 1 || height < 1 || depth < 1 ||
        width > 1024 || height > 1024 || depth > 1024) return {};
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) *
                            static_cast<size_t>(depth) * 4u;
    if (rgbaBytes != expected) return {};
    return AssetManager::EncodeVolumeRGBA(width, height, depth, rgba);
}

std::vector<uint8_t> ConvertImageToLfrg(const std::string& inputPath, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!ReadFileBytes(inputPath, bytes, error)) return {};
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
    if (!AssetManager::DecodeTextureImage(bytes.data(), bytes.size(), inputPath,
                                          width, height, rgba, error)) return {};
    return AssetManager::EncodeTextureRGBA(width, height, rgba.data());
}

std::vector<uint8_t> ConvertObjToLfmh(const std::string& inputPath, std::string* error) {
    std::vector<uint8_t> bytes;
    if (!ReadFileBytes(inputPath, bytes, error)) return {};
    std::vector<Vertex3D> vertices;
    std::vector<uint32_t> indices;
    if (!AssetManager::DecodeObj(bytes.data(), bytes.size(), vertices, indices, error)) return {};
    return AssetManager::EncodeMesh(vertices.data(), static_cast<int>(vertices.size()),
                                    indices.data(), static_cast<int>(indices.size()));
}

bool ParseAssetType(const std::string& name, AssetType& out) {
    const std::string n = Lower(Trim(name));
    if (n == "bytes") out = AssetType::Bytes;
    else if (n == "texture") out = AssetType::Texture;
    else if (n == "mesh") out = AssetType::Mesh;
    else if (n == "sound") out = AssetType::Sound;
    else if (n == "data") out = AssetType::Data;
    else if (n == "volume") out = AssetType::VolumeTexture;
    else if (n == "shader") out = AssetType::Shader;
    else return false;
    return true;
}

const char* AssetTypeName(AssetType type) {
    switch (type) {
    case AssetType::Bytes: return "bytes";
    case AssetType::Texture: return "texture";
    case AssetType::Mesh: return "mesh";
    case AssetType::Sound: return "sound";
    case AssetType::Data: return "data";
    case AssetType::VolumeTexture: return "volume";
    case AssetType::Shader: return "shader";
    default: return "unknown";
    }
}

std::string BundleExtension(AssetType type) {
    switch (type) {
    case AssetType::Texture: return ".lfrg";
    case AssetType::Mesh: return ".lfmh";
    case AssetType::VolumeTexture: return ".lfv3";
    case AssetType::Sound: return ".wav";
    case AssetType::Data: return ".dat";
    case AssetType::Shader: return ".hlsl";
    default: return ".bin";
    }
}

bool ParseManifest(const std::string& text, std::vector<ManifestItem>& out,
                   std::string* error) {
    out.clear();
    size_t lineNo = 0;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        ++lineNo;
        const size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        line = Trim(line);
        if (line.empty()) continue;
        const std::vector<std::string> cols = Split(line, '|');
        if (cols.size() < 3) {
            if (error) *error = "manifest line " + std::to_string(lineNo) + ": expected key | type | source [| converter]";
            return false;
        }
        ManifestItem item;
        item.key = Trim(cols[0]);
        const std::string typeName = Trim(cols[1]);
        item.source = Trim(cols[2]);
        for (size_t i = 3; i < cols.size(); ++i) {
            if (i > 3) item.converter += ' ';
            item.converter += Trim(cols[i]);
        }
        if (item.key.empty() || item.key.size() > 4096 || item.source.empty() ||
            !ParseAssetType(typeName, item.type)) {
            if (error) *error = "manifest line " + std::to_string(lineNo) + ": invalid key/type/source";
            return false;
        }
        for (const ManifestItem& prev : out) {
            if (prev.key == item.key) {
                if (error) *error = "manifest line " + std::to_string(lineNo) + ": duplicate key " + item.key;
                return false;
            }
        }
        out.push_back(std::move(item));
    }
    return true;
}

bool BuildBundleFromManifest(const std::string& manifestPath, Bundle& out,
                             std::string* error) {
    if (error) error->clear();
    std::vector<uint8_t> raw;
    if (!ReadFileBytes(manifestPath, raw, error)) return false;
    const std::string manifestText(reinterpret_cast<const char*>(raw.data()), raw.size());
    std::vector<ManifestItem> items;
    if (!ParseManifest(manifestText, items, error)) return false;

    Bundle bundle;
    const std::filesystem::path base = std::filesystem::path(manifestPath).parent_path();
    for (const ManifestItem& item : items) {
        const std::string source = (base / std::filesystem::path(item.source)).string();
        std::vector<uint8_t> bytes;
        if (!ReadFileBytes(source, bytes, error)) return false;
        const std::string conv = Lower(Trim(item.converter));
        if (conv.empty()) {
            // Copy original bytes as-is.
        } else if (conv == "obj") {
            bytes = ConvertObjToLfmh(source, error);
        } else if (conv == "image") {
            bytes = ConvertImageToLfrg(source, error);
        } else {
            const std::vector<std::string> parts = Split(conv, ' ');
            int w = 0, h = 0, d = 0;
            if (parts.size() == 3 && parts[0] == "rgba2d" &&
                ParsePositiveInt(parts[1], w) && ParsePositiveInt(parts[2], h)) {
                bytes = ConvertRawToTextureLfrg(bytes.data(), bytes.size(), w, h);
                if (bytes.empty()) {
                    if (error) *error = "invalid rgba2d payload: " + source;
                    return false;
                }
            } else if (parts.size() == 4 && parts[0] == "rgba3d" &&
                       ParsePositiveInt(parts[1], w) && ParsePositiveInt(parts[2], h) &&
                       ParsePositiveInt(parts[3], d)) {
                bytes = ConvertRawToVolumeLfv3(bytes.data(), bytes.size(), w, h, d);
                if (bytes.empty()) {
                    if (error) *error = "invalid rgba3d payload: " + source;
                    return false;
                }
            } else {
                if (error) *error = "unknown converter: " + item.converter;
                return false;
            }
        }
        if (bytes.empty() && !conv.empty()) {
            if (error && error->empty()) *error = "converter produced empty payload: " + source;
            return false;
        }
        if (!bundle.Add(item.type, item.key, std::move(bytes))) {
            if (error) *error = "cannot add bundle entry: " + item.key;
            return false;
        }
    }
    out = std::move(bundle);
    return true;
}

bool ExtractBundle(const Bundle& bundle, const std::string& outDir,
                   std::string* error) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(outDir), ec);
    if (ec) {
        if (error) *error = "cannot create output directory: " + outDir;
        return false;
    }
    for (const BundleEntry& e : bundle.entries) {
        const std::string path = (std::filesystem::path(outDir) /
                                  (e.key + BundleExtension(e.type))).string();
        if (!WriteFileBytes(path, e.bytes.data(), e.bytes.size(), error)) return false;
    }
    return true;
}

} // namespace lightfeather
