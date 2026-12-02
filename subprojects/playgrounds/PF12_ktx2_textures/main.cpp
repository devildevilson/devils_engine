#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <ktx.h>
#include <png.h>
#include <vulkan/vulkan_core.h>

#include <devils_engine/demiurg/module_interface.h>
#include <devils_engine/demiurg/resource_path.h>
#include <devils_engine/demiurg/synchronous_loader.h>
#include <devils_engine/playground/cli.h>
#include <devils_engine/playground/resource_session.h>
#include <devils_engine/utils/atomic_file.h>
#include <devils_engine/utils/error.h>

namespace {

using namespace devils_engine;
namespace fs = std::filesystem;

constexpr uint32_t max_side = 2048;
constexpr size_t max_container_bytes = 20 * 1024 * 1024;
constexpr uint32_t zstd_level = 9;
using texture_ptr = std::unique_ptr<ktxTexture2, decltype(&ktxTexture2_Destroy)>;

struct image {
  uint32_t width;
  uint32_t height;
  std::vector<uint8_t> pixels;
};

struct variant {
  std::string_view name;
  bool uastc;
  bool zstd;
};

constexpr std::array variants{
  variant{"rgba8", false, false}, variant{"rgba8_zstd", false, true},
  variant{"uastc", true, false}, variant{"uastc_zstd", true, true}
};

void check_ktx(KTX_error_code code, const std::string_view operation, const std::string_view asset) {
  if (code != KTX_SUCCESS) utils::error{}("PF12 '{}': {} failed: {}", asset, operation, ktxErrorString(code));
}

image make_pattern() {
  image result{128, 96, {}};
  result.pixels.reserve(size_t(result.width) * result.height * 4);
  for (uint32_t y = 0; y < result.height; ++y) {
    for (uint32_t x = 0; x < result.width; ++x) {
      const bool checker = ((x / 16 + y / 16) % 2) != 0;
      result.pixels.insert(result.pixels.end(), {uint8_t(2 * x), uint8_t(255 * y / (result.height - 1)),
                                                uint8_t(checker ? 192 : 40), uint8_t(x < 64 ? 255 : 128)});
    }
  }
  return result;
}

image read_png(const std::string& path) {
  struct png_reader {
    png_image value{};
    ~png_reader() { png_image_free(&value); }
  } reader;
  auto& png = reader.value;
  png.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_file(&png, path.c_str())) {
    utils::error{}("PF12 PNG '{}': {}", path, png.message);
  }
  if (png.width == 0 || png.height == 0 || png.width > max_side || png.height > max_side) {
    utils::error{}("PF12 PNG '{}': dimensions {}x{} outside [1, {}]", path, png.width, png.height, max_side);
  }
  png.format = PNG_FORMAT_RGBA;
  image result{png.width, png.height, std::vector<uint8_t>(PNG_IMAGE_SIZE(png))};
  if (!png_image_finish_read(&png, nullptr, result.pixels.data(), 0, nullptr)) {
    utils::error{}("PF12 PNG '{}': {}", path, png.message);
  }
  return result;
}

texture_ptr create_texture(const image& source, const std::string_view asset) {
  ktxTextureCreateInfo create{};
  create.vkFormat = VK_FORMAT_R8G8B8A8_SRGB;
  create.baseWidth = source.width;
  create.baseHeight = source.height;
  create.baseDepth = 1;
  create.numDimensions = 2;
  create.numLevels = create.numLayers = create.numFaces = 1;
  ktxTexture2* raw = nullptr;
  check_ktx(ktxTexture2_Create(&create, KTX_TEXTURE_CREATE_ALLOC_STORAGE, &raw), "create KTX2", asset);
  texture_ptr texture(raw, &ktxTexture2_Destroy);
  check_ktx(ktxTexture_SetImageFromMemory(ktxTexture(raw), 0, 0, 0, source.pixels.data(), source.pixels.size()),
            "set RGBA8 pixels", asset);
  return texture;
}

void write_texture(ktxTexture2& texture, const fs::path& path) {
  const auto name = path.generic_string();
  ktx_uint8_t* data = nullptr;
  ktx_size_t size = 0;
  check_ktx(ktxTexture2_WriteToMemory(&texture, &data, &size), "serialize KTX2", name);
  const std::unique_ptr<ktx_uint8_t, decltype(&std::free)> buffer(data, &std::free);
  const auto saved = file_io::atomic_replace(name, std::span<const uint8_t>(data, size));
  if (!saved) {
    utils::error{}("PF12 '{}': write failed at {}: {}", name, file_io::atomic_file_stage_name(saved.error().stage),
                   saved.error().code.message());
  }
}

class texture_resource final : public demiurg::resource_interface {
public:
  bool uastc = false;
  bool zstd = false;
  size_t stored_bytes = 0;
  std::vector<uint8_t> blocks;
  image decoded{};

  texture_resource() {
    set_flag(demiurg::resource_flags::binary, true);
    set_flag(demiurg::resource_flags::warm_and_hot_same, true);
  }

  void load_cold(const utils::safe_handle_t&) override {
    if (raw_size == 0 || raw_size > max_container_bytes) {
      utils::error{}("PF12 '{}': container size {} outside [1, {}]", id, raw_size, max_container_bytes);
    }
    const auto bytes = module->load_binary(path);
    if (bytes.size() != raw_size) utils::error{}("PF12 '{}': read {} of {} bytes", id, bytes.size(), raw_size);
    ktxTexture2* raw = nullptr;
    check_ktx(ktxTexture2_CreateFromMemory(bytes.data(), bytes.size(), KTX_TEXTURE_CREATE_NO_FLAGS, &raw),
              "read KTX2 header", id);
    texture_ptr texture(raw, &ktxTexture2_Destroy);
    if (raw->numDimensions != 2 || raw->isArray || raw->isCubemap || raw->numLevels != 1 ||
        raw->baseWidth == 0 || raw->baseHeight == 0 || raw->baseWidth > max_side || raw->baseHeight > max_side) {
      utils::error{}("PF12 '{}': expected one 2D level within {}x{}", id, max_side, max_side);
    }
    const bool basis = ktxTexture2_NeedsTranscoding(raw);
    const bool rgba = raw->vkFormat == VK_FORMAT_R8G8B8A8_SRGB || raw->vkFormat == VK_FORMAT_R8G8B8A8_UNORM;
    const bool has_uastc = basis && ktxTexture2_GetColorModel_e(raw) == KHR_DF_MODEL_UASTC;
    if (!has_uastc && (!rgba || basis)) utils::error{}("PF12 '{}': expected RGBA8 or UASTC", id);
    const bool has_zstd = raw->supercompressionScheme == KTX_SS_ZSTD;
    if (!has_zstd && raw->supercompressionScheme != KTX_SS_NONE) {
      utils::error{}("PF12 '{}': expected no supercompression or Zstd, got {}", id, unsigned(raw->supercompressionScheme));
    }

    const size_t rgba_bytes = size_t(raw->baseWidth) * raw->baseHeight * 4;
    const size_t level_size = has_uastc ? size_t((raw->baseWidth + 3) / 4) * ((raw->baseHeight + 3) / 4) * 16 : rgba_bytes;
    const size_t original_size = raw->dataSize;
    const auto inflated = ktxTexture_GetDataSizeUncompressed(ktxTexture(raw));
    if (inflated != level_size) {
      utils::error{}("PF12 '{}': declared inflated level {} bytes, expected {}", id, inflated, level_size);
    }
    check_ktx(ktxTexture2_LoadImageData(raw, nullptr, 0), "load image level", id);
    if (raw->pData == nullptr || raw->dataSize != level_size) utils::error{}("PF12 '{}': incorrect loaded level size", id);
    std::vector<uint8_t> loaded_blocks;
    if (has_uastc) {
      loaded_blocks.assign(raw->pData, raw->pData + level_size);
      check_ktx(ktxTexture2_TranscodeBasis(raw, KTX_TTF_RGBA32, 0), "transcode UASTC to RGBA8", id);
    }
    if (raw->pData == nullptr || raw->dataSize != rgba_bytes) utils::error{}("PF12 '{}': incorrect RGBA8 size", id);
    decoded = {raw->baseWidth, raw->baseHeight, {raw->pData, raw->pData + rgba_bytes}};
    blocks = std::move(loaded_blocks);
    uastc = has_uastc;
    zstd = has_zstd;
    stored_bytes = original_size;
  }

  void load_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override {
    decoded = {};
    blocks = {};
    uastc = false;
    zstd = false;
    stored_bytes = 0;
  }
};

void configure(playground::resource_session& session, const fs::path& module) {
  session.registry().register_type<texture_resource>("textures", "ktx2");
  session.parse({module});
}

const texture_resource& load_texture(playground::resource_session& session, const std::string_view id) {
  auto& registry = session.registry();
  auto* texture = registry.get<texture_resource>(id);
  if (texture == nullptr) utils::error{}("PF12 texture '{}' is missing from the module", id);
  demiurg::synchronous_loader{}.load(texture);
  return registry.require<texture_resource>(id, "PF12 texture");
}

void report(const texture_resource& texture) {
  const auto& decoded = texture.decoded;
  std::cout << texture.id << ' ' << decoded.width << 'x' << decoded.height << ' '
            << (texture.uastc ? "UASTC" : "RGBA8") << ' ' << (texture.zstd ? "Zstd" : "none") << ": "
            << texture.raw_size << " file bytes, " << texture.stored_bytes << " stored level bytes, "
            << (texture.uastc ? texture.blocks.size() : decoded.pixels.size()) << " inflated level bytes, "
            << decoded.pixels.size() << " decoded RGBA8 bytes\n";
}

void pack_and_verify(const fs::path& module, const image& source) {
  const auto directory = module / "textures";
  fs::create_directories(directory);
  for (const bool compressed : {false, true}) {
    auto texture = create_texture(source, module.generic_string());
    if (compressed) {
      ktxBasisParams params{};
      params.structSize = sizeof(params);
      params.threadCount = 1;
      params.uastc = KTX_TRUE;
      params.uastcFlags = KTX_PACK_UASTC_LEVEL_DEFAULT;
      check_ktx(ktxTexture2_CompressBasisEx(texture.get(), &params), "encode UASTC", module.generic_string());
    }
    const auto& plain = variants[compressed ? 2 : 0];
    const auto& wrapped = variants[compressed ? 3 : 1];
    write_texture(*texture, directory / (std::string(plain.name) + ".ktx2"));
    check_ktx(ktxTexture2_DeflateZstd(texture.get(), zstd_level), "supercompress Zstd", module.generic_string());
    write_texture(*texture, directory / (std::string(wrapped.name) + ".ktx2"));
  }

  playground::resource_session session(module);
  configure(session, module);
  std::array<const texture_resource*, variants.size()> loaded{};
  for (size_t i = 0; i < variants.size(); ++i) {
    const auto& mode = variants[i];
    const auto& texture = load_texture(session, "textures/" + std::string(mode.name));
    if (texture.uastc != mode.uastc || texture.zstd != mode.zstd ||
        texture.decoded.width != source.width || texture.decoded.height != source.height) {
      utils::error{}("PF12 '{}': KTX2 round trip changed format or dimensions", texture.id);
    }
    loaded[i] = &texture;
    report(texture);
  }
  if (loaded[0]->decoded.pixels != source.pixels || loaded[1]->decoded.pixels != source.pixels) {
    utils::error{}("PF12 '{}': RGBA8 round trip changed pixels", module.generic_string());
  }
  if (loaded[2]->blocks != loaded[3]->blocks || loaded[2]->decoded.pixels != loaded[3]->decoded.pixels) {
    utils::error{}("PF12 '{}': Zstd round trip changed UASTC", module.generic_string());
  }
  double squared_error = 0;
  for (size_t i = 0; i < source.pixels.size(); ++i) {
    const int difference = int(source.pixels[i]) - int(loaded[2]->decoded.pixels[i]);
    squared_error += difference * difference;
  }
  std::cout << "Verified exact RGBA8 pixels and exact UASTC blocks after Zstd.\n"
            << "UASTC decode RGBA8 RMSE: " << std::fixed << std::setprecision(3)
            << std::sqrt(squared_error / double(source.pixels.size())) << " / 255\n";
}

} // namespace

int main(int argc, char** argv) try {
  using namespace devils_engine;
  CLI::App app{"PF12 — KTX2 packing and loading through demiurg"};
  std::string pack, png, module, texture = "/textures/uastc_zstd";
  auto* pack_option = app.add_option("--pack", pack, "Write four KTX2 variants into MODULE/textures and verify them");
  auto* module_option = app.add_option("--module", module, "Load a KTX2 resource from this folder or archive");
  pack_option->excludes(module_option);
  app.add_option("--png", png, "Pack this PNG instead of the built-in pattern")->needs(pack_option);
  app.add_option("--texture", texture, "Resource ID to load")->capture_default_str()->needs(module_option);
  if (const auto result = playground::parse_cli(app, argc, argv)) return *result;
  if (pack.empty() && module.empty()) {
    std::cerr << "Specify --pack=MODULE or --module=MODULE\n";
    return 2;
  }
  if (!pack.empty()) {
    pack_and_verify(pack, png.empty() ? make_pattern() : read_png(png));
  } else {
    playground::resource_session session(module);
    configure(session, module);
    report(load_texture(session, demiurg::absolute_resource_path("", texture)));
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
