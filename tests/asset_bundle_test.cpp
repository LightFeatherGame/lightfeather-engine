#include "lightfeather_asset_bundle.h"
#include "lightfeather_data.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace lightfeather;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const char* message) {
    ++g_checks;
    if (!condition) {
        std::cerr << "FAIL: " << message << "\n";
        ++g_failures;
    }
}

std::vector<uint8_t> MakeRgba(int pixels) {
    std::vector<uint8_t> rgba(static_cast<size_t>(pixels) * 4u);
    for (size_t i = 0; i < rgba.size(); ++i) rgba[i] = static_cast<uint8_t>(i * 7u + 3u);
    return rgba;
}

void WriteTemp(const std::string& path, const void* data, size_t size) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
}

std::vector<uint8_t> ReadTemp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
}

// Minimal 2x2 24-bit BMP (4-byte row padding) for the image -> LFRG pipeline check.
std::vector<uint8_t> MakeTinyBmp() {
    std::vector<uint8_t> bmp(54 + 16, 0);
    bmp[0] = 'B'; bmp[1] = 'M';
    bmp[2] = 70; // file size
    bmp[10] = 54; // pixel offset
    bmp[14] = 40; // DIB header size
    bmp[18] = 2;  // width
    bmp[22] = 2;  // height
    bmp[26] = 1;  // planes
    bmp[28] = 24; // bpp
    bmp[34] = 16; // image size (2 rows x 8 padded bytes)
    const uint8_t rgb[16] = {
        10, 20, 30,  40, 50, 60,  0, 0,
        70, 80, 90, 100, 110, 120, 0, 0
    };
    std::memcpy(bmp.data() + 54, rgb, sizeof(rgb));
    return bmp;
}

void TestBundleRoundTripAndCorruption() {
    const std::vector<uint8_t> rgba = MakeRgba(4);
    const std::vector<uint8_t> lfrg = ConvertRawToTextureLfrg(rgba.data(), rgba.size(), 2, 2);
    const std::vector<uint8_t> lfv3 = ConvertRawToVolumeLfv3(rgba.data(), rgba.size(), 2, 2, 1);
    Check(lfrg.size() == 12 + 16 && lfv3.size() == 20 + 16, "raw converters produce LFRG and LFV3");

    Bundle bundle;
    Check(bundle.Add(AssetType::Texture, "checker", lfrg), "add texture entry");
    Check(bundle.Add(AssetType::VolumeTexture, "fog", lfv3), "add volume entry");
    Check(bundle.Add(AssetType::Bytes, "notes", { 1, 2, 3, 4 }), "add bytes entry");
    Check(!bundle.Add(AssetType::Bytes, "notes", { 9 }), "duplicate key is rejected");
    Check(!bundle.Add(AssetType::Bytes, "../escape", { 1 }), "path traversal key is rejected");
    Check(bundle.Verify(), "bundle verifies");

    const std::vector<uint8_t> encoded = EncodeBundle(bundle);
    Check(encoded.size() == kBundleHeaderSize + 3 * kBundleRecordSize +
          7 + 3 + 5 + 28 + 36 + 4, "encoded bundle size matches header + table + payloads");

    Bundle decoded;
    std::string error;
    const bool decodedOk = DecodeBundle(encoded.data(), encoded.size(), decoded, &error);
    if (!decodedOk) std::cerr << "  decode error: " << error << "\n";
    Check(decodedOk && error.empty(), "bundle decodes cleanly");
    Check(decoded.entries.size() == 3, "entry count survives round-trip");
    const BundleEntry* c = decoded.Find(AssetType::Texture, "checker");
    const BundleEntry* f = decoded.Find(AssetType::VolumeTexture, "fog");
    const BundleEntry* n = decoded.Find(AssetType::Bytes, "notes");
    Check(c && c->bytes == lfrg, "texture payload round-trips");
    Check(f && f->bytes == lfv3, "volume payload round-trips");
    Check(n && n->bytes == std::vector<uint8_t>{ 1, 2, 3, 4 }, "bytes payload round-trips");

    std::vector<uint8_t> corrupted = encoded;
    corrupted[corrupted.size() - 1] ^= 0xFFu;
    Check(!DecodeBundle(corrupted.data(), corrupted.size(), decoded, &error) &&
          error.find("checksum") != std::string::npos, "payload corruption is detected by CRC32C");
    corrupted = encoded;
    corrupted[8] ^= 0x01u;
    Check(!DecodeBundle(corrupted.data(), corrupted.size(), decoded, &error),
          "header checksum corruption is detected");
    Check(!DecodeBundle(encoded.data(), encoded.size() - 1, decoded, &error),
          "truncated bundle is rejected");
}

void TestManifestPipeline() {
    const std::string dir = (std::filesystem::temp_directory_path() / "lf_bundle_test").string();
    std::filesystem::create_directories(dir);
    const std::string objPath = dir + "/quad.obj";
    const std::string rgba2dPath = dir + "/checker.rgba";
    const std::string rgba3dPath = dir + "/fog.rgba";
    const std::string bmpPath = dir + "/swatch.bmp";
    const std::string notesPath = dir + "/notes.txt";
    const std::string manifestPath = dir + "/manifest.txt";
    const std::string bundlePath = dir + "/scene.lfbp";
    const std::string extractDir = dir + "/out";

    const char* obj =
        "# quad\n"
        "v -0.5 -0.5 0\nv 0.5 -0.5 0\nv 0.5 0.5 0\nv -0.5 0.5 0\n"
        "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
        "f 1/1 2/2 3/3 4/4\n";
    WriteTemp(objPath, obj, std::strlen(obj));
    const std::vector<uint8_t> rgba2d = MakeRgba(4);
    WriteTemp(rgba2dPath, rgba2d.data(), rgba2d.size());
    const std::vector<uint8_t> rgba3d = MakeRgba(8);
    WriteTemp(rgba3dPath, rgba3d.data(), rgba3d.size());
    const std::vector<uint8_t> bmp = MakeTinyBmp();
    WriteTemp(bmpPath, bmp.data(), bmp.size());
    const char* notes = "hello pipeline";
    WriteTemp(notesPath, notes, std::strlen(notes));

    const char* manifest =
        "# comment\n"
        "quad | mesh | quad.obj | obj\n"
        "checker | texture | checker.rgba | rgba2d 2 2\n"
        "fog | volume | fog.rgba | rgba3d 2 2 2\n"
        "swatch | texture | swatch.bmp | image\n"
        "notes | bytes | notes.txt\n";
    WriteTemp(manifestPath, manifest, std::strlen(manifest));

    std::vector<ManifestItem> items;
    std::string error;
    Check(ParseManifest(manifest, items, &error) && items.size() == 5,
          "manifest parses 5 items and skips comments");

    Bundle bundle;
    const bool built = BuildBundleFromManifest(manifestPath, bundle, &error);
    if (!built) std::cerr << "  manifest error: " << error << "\n";
    Check(built && error.empty(), "manifest builds a bundle");
    Check(bundle.Save(bundlePath, &error), "bundle saves to disk");
    Check(bundle.Load(bundlePath, &error), "bundle loads from disk");

    const BundleEntry* meshEntry = bundle.Find(AssetType::Mesh, "quad");
    Check(meshEntry != nullptr && meshEntry->bytes.size() > 20, "OBJ converted to LFMH");
    std::vector<Vertex3D> vertices;
    std::vector<uint32_t> indices;
    Check(meshEntry != nullptr &&
          AssetManager::DecodeMeshData(meshEntry->bytes.data(), meshEntry->bytes.size(),
                                       "quad.lfmh", vertices, indices, &error),
          "converted LFMH is accepted by the runtime OBJ/LFMH decoder");
    Check(indices.size() == 6 && vertices.size() >= 4, "quad fans into two triangles");
    Check(meshEntry->crc32c == DataStore::Crc32c(meshEntry->bytes.data(), meshEntry->bytes.size()),
          "converted LFMH checksum is valid");

    const BundleEntry* texEntry = bundle.Find(AssetType::Texture, "checker");
    int width = 0, height = 0;
    std::vector<uint8_t> decodedRgba;
    Check(texEntry != nullptr &&
          AssetManager::DecodeTextureImage(texEntry->bytes.data(), texEntry->bytes.size(),
                                           "checker.lfrg", width, height, decodedRgba, &error) &&
          width == 2 && height == 2 && decodedRgba == rgba2d,
          "converted LFRG decodes to the original RGBA pixels");

    const BundleEntry* volEntry = bundle.Find(AssetType::VolumeTexture, "fog");
    VolumeTextureData volume;
    Check(volEntry != nullptr &&
          AssetManager::DecodeVolumeImage(volEntry->bytes.data(), volEntry->bytes.size(),
                                          volume, &error) &&
          volume.width == 2 && volume.height == 2 && volume.depth == 2 &&
          volume.rgba == rgba3d, "converted LFV3 decodes to the original voxels");

    const BundleEntry* bmpEntry = bundle.Find(AssetType::Texture, "swatch");
    Check(bmpEntry != nullptr && bmpEntry->bytes.size() == 12 + 16,
          "BMP converted to LFRG 2x2 RGBA8");

    Check(ExtractBundle(bundle, extractDir, &error) &&
          ReadTemp(extractDir + "/quad.lfmh") == meshEntry->bytes &&
          ReadTemp(extractDir + "/notes.bin") == std::vector<uint8_t>(notes, notes + std::strlen(notes)),
          "bundle extracts payloads with type extensions");

    std::vector<ManifestItem> bad;
    Check(!ParseManifest("a | texture | x.png\na | mesh | y.obj\n", bad, &error),
          "duplicate manifest keys are rejected");
    Check(!ParseManifest("bad | unknown | x.bin\n", bad, &error),
          "unknown manifest asset type is rejected");
    Check(!BuildBundleFromManifest(dir + "/missing.txt", bundle, &error),
          "missing manifest fails cleanly");

    std::filesystem::remove_all(dir);
}

} // namespace

int main() {
    TestBundleRoundTripAndCorruption();
    TestManifestPipeline();
    std::cout << "asset_bundle: " << g_checks << " checks, " << g_failures << " failures\n";
    return g_failures == 0 ? 0 : 1;
}
