#include "SkinEditorModel.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <sstream>

namespace rgsdaw::app {

namespace fs = std::filesystem;
using Json = nlohmann::json;

Hsv ToHsv(ui::Color c) {
    const float r = static_cast<float>(c.r) / 255.0f, g = static_cast<float>(c.g) / 255.0f, b = static_cast<float>(c.b) / 255.0f;
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    Hsv out;
    out.v = mx;
    out.s = mx > 0.0f ? d / mx : 0.0f;
    if (d > 0.0f) {
        float h;
        if (mx == r) h = std::fmod((g - b) / d, 6.0f);
        else if (mx == g) h = (b - r) / d + 2.0f;
        else h = (r - g) / d + 4.0f;
        out.h = h * 60.0f;
        if (out.h < 0.0f) out.h += 360.0f;
    }
    return out;
}

ui::Color FromHsv(Hsv hsv, std::uint8_t alpha) {
    const float h = std::fmod(std::fmod(hsv.h, 360.0f) + 360.0f, 360.0f) / 60.0f;
    const float s = std::clamp(hsv.s, 0.0f, 1.0f), v = std::clamp(hsv.v, 0.0f, 1.0f);
    const float c = v * s, x = c * (1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f)), m = v - c;
    float r = 0, g = 0, b = 0;
    switch (static_cast<int>(h) % 6) {
    case 0: r = c; g = x; break;
    case 1: r = x; g = c; break;
    case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;
    case 4: r = x; b = c; break;
    default: r = c; b = x; break;
    }
    auto byte = [m](float f) { return static_cast<std::uint8_t>(std::lround(std::clamp(f + m, 0.0f, 1.0f) * 255.0f)); };
    return {byte(r), byte(g), byte(b), alpha};
}

std::string UniqueSkinName(const SkinLibrary& lib, const std::string& base) {
    std::string name = base + " copy";
    for (int n = 2; lib.Find(name) != nullptr || IsPremade(name); ++n) name = base + " copy " + std::to_string(n);
    return name;
}

void SkinEditorModel::Begin(const Skin& skin, bool premade) {
    working_ = skin;
    original_ = skin;
    premade_ = premade;
}

int SkinEditorModel::ColorCount() const {
    return static_cast<int>(working_.channelColors.size() + SkinColorFields().size());
}

std::string SkinEditorModel::ColorName(int index) const {
    const int channels = static_cast<int>(working_.channelColors.size());
    if (index < channels) return "channels[" + std::to_string(index) + "]";
    return SkinColorFields()[static_cast<std::size_t>(index - channels)].name;
}

std::string SkinEditorModel::ColorDescription(int index) const {
    const int channels = static_cast<int>(working_.channelColors.size());
    if (index < channels) return "Channel colour " + std::to_string(index + 1);
    return SkinColorFields()[static_cast<std::size_t>(index - channels)].description;
}

ui::Color SkinEditorModel::GetColor(int index) const {
    const int channels = static_cast<int>(working_.channelColors.size());
    if (index < 0 || index >= ColorCount()) return {};
    if (index < channels) return working_.channelColors[static_cast<std::size_t>(index)];
    return working_.*SkinColorFields()[static_cast<std::size_t>(index - channels)].member;
}

void SkinEditorModel::SetColor(int index, ui::Color c) {
    const int channels = static_cast<int>(working_.channelColors.size());
    if (index < 0 || index >= ColorCount()) return;
    if (index < channels) {
        working_.channelColors[static_cast<std::size_t>(index)] = c;
        return;
    }
    ui::Color& target = working_.*SkinColorFields()[static_cast<std::size_t>(index - channels)].member;
    if (&target == &working_.accent) {
        // Colours made from the accent (same colour, see-through) follow it,
        // unless they were set to something else.
        for (ui::Color* derived : {&working_.accentSoft, &working_.selection}) {
            if (derived->r == target.r && derived->g == target.g && derived->b == target.b) *derived = {c.r, c.g, c.b, derived->a};
        }
    }
    target = c;
}

ui::Color SkinEditorModel::DefaultColor(int index) const {
    const Skin& d = DefaultSkin();
    const int channels = static_cast<int>(d.channelColors.size());
    if (index < 0 || index >= ColorCount()) return {};
    if (index < channels) return d.channelColors[static_cast<std::size_t>(index)];
    return d.*SkinColorFields()[static_cast<std::size_t>(index - channels)].member;
}

int SkinEditorModel::ColorIndexOf(const std::string& name) const {
    for (int i = 0; i < ColorCount(); ++i) {
        if (ColorName(i) == name) return i;
    }
    return -1;
}

void SkinEditorModel::SetSize(int index, float value) {
    const auto& fields = SkinSizeFields();
    if (index < 0 || index >= static_cast<int>(fields.size()) || !std::isfinite(value)) return;
    const SkinSizeField& f = fields[static_cast<std::size_t>(index)];
    working_.*f.member = std::clamp(value, f.min, f.max);
}

float SkinEditorModel::GetSize(int index) const {
    const auto& fields = SkinSizeFields();
    if (index < 0 || index >= static_cast<int>(fields.size())) return 0.0f;
    return working_.*fields[static_cast<std::size_t>(index)].member;
}

void SkinEditorModel::SetRadiusScale(float value) {
    if (std::isfinite(value)) working_.radiusScale = std::clamp(value, kMinRadiusScale, kMaxRadiusScale);
}

void SkinEditorModel::SetImage(const std::string& slot, const PanelImage& image) {
    if (std::find_if(kSkinImageSlots.begin(), kSkinImageSlots.end(), [&](const char* s) { return slot == s; }) == kSkinImageSlots.end()) return;
    if (image.source.empty()) {
        working_.images.erase(slot);
        return;
    }
    PanelImage img = image;
    img.opacity = std::clamp(img.opacity, 0.0f, 1.0f);
    img.blur = std::clamp(img.blur, 0.0f, 64.0f);
    img.scale = std::clamp(img.scale, 0.1f, 10.0f);
    working_.images[slot] = img;
}

const PanelImage* SkinEditorModel::Image(const std::string& slot) const {
    const auto it = working_.images.find(slot);
    return it == working_.images.end() ? nullptr : &it->second;
}

void SkinEditorModel::SetFonts(const std::string& regular, const std::string& bold) {
    working_.fontRegular = regular;
    working_.fontBold = bold;
}

std::string SkinEditorModel::SaveName(const SkinLibrary& lib) const {
    if (premade_ || IsPremade(working_.name)) return UniqueSkinName(lib, working_.name);
    return working_.name;
}

void SkinEditorModel::MarkSaved(const std::string& name) {
    working_.name = name;
    original_ = working_;
    premade_ = false;
}

// --- Base64 ------------------------------------------------------------------------

namespace {
constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
}

std::string Base64Encode(const std::vector<std::uint8_t>& bytes) {
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    std::size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const std::uint32_t n = (std::uint32_t{bytes[i]} << 16) | (std::uint32_t{bytes[i + 1]} << 8) | bytes[i + 2];
        out += kAlphabet[(n >> 18) & 63];
        out += kAlphabet[(n >> 12) & 63];
        out += kAlphabet[(n >> 6) & 63];
        out += kAlphabet[n & 63];
    }
    if (i < bytes.size()) {
        std::uint32_t n = std::uint32_t{bytes[i]} << 16;
        if (i + 1 < bytes.size()) n |= std::uint32_t{bytes[i + 1]} << 8;
        out += kAlphabet[(n >> 18) & 63];
        out += kAlphabet[(n >> 12) & 63];
        out += i + 1 < bytes.size() ? kAlphabet[(n >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::optional<std::vector<std::uint8_t>> Base64Decode(const std::string& text) {
    auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<std::uint8_t> out;
    std::uint32_t acc = 0;
    int bits = 0, pad = 0;
    for (char c : text) {
        if (c == '\n' || c == '\r' || c == ' ') continue;
        if (c == '=') {
            ++pad;
            continue;
        }
        if (pad > 0) return std::nullopt; // data after padding
        const int v = value(c);
        if (v < 0) return std::nullopt;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((acc >> bits) & 0xFFu));
        }
    }
    if (pad > 2) return std::nullopt;
    return out;
}

// --- Packages ----------------------------------------------------------------------

bool ExportSkinPackage(const Skin& skin, const fs::path& skinFolder, const fs::path& out, std::string& error) {
    Json root = Json::parse(WriteSkin(skin));
    Json embedded = Json::object();
    for (const auto& [slot, img] : skin.images) {
        if (img.source.empty() || img.source.rfind("texture:", 0) == 0) continue;
        if (embedded.contains(img.source)) continue;
        std::ifstream in(fs::path(img.source).is_absolute() ? fs::path(img.source) : skinFolder / img.source, std::ios::binary);
        if (!in) {
            error = "image " + img.source + " for " + slot + " is missing";
            return false;
        }
        const std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        embedded[img.source] = Base64Encode(bytes);
    }
    root["embeddedImages"] = std::move(embedded);
    std::error_code ec;
    if (out.has_parent_path()) fs::create_directories(out.parent_path(), ec);
    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "cannot write " + out.string();
        return false;
    }
    file << root.dump(2) << '\n';
    if (!file) {
        error = "cannot write " + out.string();
        return false;
    }
    return true;
}

std::optional<Skin> ImportSkinPackage(const fs::path& file, const fs::path& skinFolder, std::vector<std::string>& problems) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        problems.push_back("cannot open " + file.string());
        return std::nullopt;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    Json root = Json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        problems.push_back(file.filename().string() + " is not a skin file");
        return std::nullopt;
    }
    SkinLoad loaded = ParseSkin(text);
    problems.insert(problems.end(), loaded.problems.begin(), loaded.problems.end());
    Skin skin = loaded.skin;
    const auto embedded = root.find("embeddedImages");
    const std::string stem = fs::path(SkinFileName(skin.name)).stem().string();
    for (auto& [slot, img] : skin.images) {
        if (img.source.rfind("texture:", 0) == 0) continue;
        const std::string original = img.source;
        if (embedded == root.end() || !embedded->is_object() || !embedded->contains(original) || !(*embedded)[original].is_string()) {
            // A plain .json next to its images: keep using the image if it's there.
            std::error_code ec;
            const fs::path beside = file.parent_path() / original;
            if (fs::exists(beside, ec) && original.find("..") == std::string::npos) {
                const fs::path dest = skinFolder / "images" / stem / fs::path(original).filename();
                fs::create_directories(dest.parent_path(), ec);
                fs::copy_file(beside, dest, fs::copy_options::overwrite_existing, ec);
                if (!ec) {
                    img.source = (fs::path("images") / stem / dest.filename()).generic_string();
                    continue;
                }
            }
            problems.push_back("image " + original + " for " + slot + " is not in the file; removed");
            img.source.clear();
            continue;
        }
        const auto bytes = Base64Decode((*embedded)[original].get<std::string>());
        // Only the file name is kept, so a package can't write outside its folder.
        const std::string name = fs::path(original).filename().string();
        if (!bytes || name.empty() || name == "." || name == "..") {
            problems.push_back("image " + original + " for " + slot + " is damaged; removed");
            img.source.clear();
            continue;
        }
        std::error_code ec;
        const fs::path dest = skinFolder / "images" / stem / name;
        fs::create_directories(dest.parent_path(), ec);
        std::ofstream out(dest, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes->data()), static_cast<std::streamsize>(bytes->size()));
        if (!out) {
            problems.push_back("cannot write " + dest.string());
            img.source.clear();
            continue;
        }
        img.source = (fs::path("images") / stem / name).generic_string();
    }
    for (auto it = skin.images.begin(); it != skin.images.end();) {
        it = it->second.source.empty() ? skin.images.erase(it) : std::next(it);
    }
    return skin;
}

} // namespace rgsdaw::app
