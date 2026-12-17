#include "Skin.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

namespace rgsdaw::app {

namespace fs = std::filesystem;
using Json = nlohmann::ordered_json;

const std::vector<SkinColorField>& SkinColorFields() {
    static const std::vector<SkinColorField> fields{
#define RGSDAW_SKIN_COLOR_FIELD(name, r, g, b, a, desc) {#name, desc, &Skin::name},
        RGSDAW_SKIN_COLORS(RGSDAW_SKIN_COLOR_FIELD)
#undef RGSDAW_SKIN_COLOR_FIELD
    };
    return fields;
}

const std::vector<SkinSizeField>& SkinSizeFields() {
    static const std::vector<SkinSizeField> fields{
#define RGSDAW_SKIN_SIZE_FIELD(name, value, lo, hi, desc) {#name, desc, &Skin::name, value, lo, hi},
        RGSDAW_SKIN_SIZES(RGSDAW_SKIN_SIZE_FIELD)
#undef RGSDAW_SKIN_SIZE_FIELD
    };
    return fields;
}

std::string ColorToHex(ui::Color c) {
    char t[16];
    if (c.a == 255) {
        std::snprintf(t, sizeof(t), "#%02X%02X%02X", c.r, c.g, c.b);
    } else {
        std::snprintf(t, sizeof(t), "#%02X%02X%02X%02X", c.r, c.g, c.b, c.a);
    }
    return t;
}

std::optional<ui::Color> ParseHexColor(const std::string& text) {
    if ((text.size() != 7 && text.size() != 9) || text[0] != '#') return std::nullopt;
    auto hex = [&](std::size_t i) -> int {
        auto digit = [](char ch) -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
            if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
            return -1;
        };
        const int hi = digit(text[i]);
        const int lo = digit(text[i + 1]);
        return hi < 0 || lo < 0 ? -1 : hi * 16 + lo;
    };
    const int r = hex(1), g = hex(3), b = hex(5);
    const int a = text.size() == 9 ? hex(7) : 255;
    if (r < 0 || g < 0 || b < 0 || a < 0) return std::nullopt;
    return ui::Color{static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g), static_cast<std::uint8_t>(b),
                     static_cast<std::uint8_t>(a)};
}

namespace {

// Allowed range for each size (logical pixels); values outside fall back.

bool FontNameOk(const std::string& f) {
    if (f.empty() || f.size() > 200) return false;
    const std::string ext = f.size() > 4 ? f.substr(f.size() - 4) : "";
    return (ext == ".ttf" || ext == ".otf") && f.find("..") == std::string::npos;
}

} // namespace

SkinLoad ParseSkin(const std::string& text) {
    SkinLoad out;
    out.skin = DefaultSkin();
    out.skin.images.clear();
    const Json root = Json::parse(text, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        out.problems.push_back("not a valid skin file (expected a JSON object); using the default skin");
        return out;
    }
    Skin& s = out.skin;
    auto problem = [&](const std::string& what) { out.problems.push_back(what); };
    if (const auto it = root.find("name"); it != root.end()) {
        if (it->is_string() && !it->get<std::string>().empty()) s.name = it->get<std::string>();
        else problem("name must be text");
    }
    if (const auto it = root.find("author"); it != root.end() && it->is_string()) s.author = it->get<std::string>();
    if (const auto it = root.find("colors"); it != root.end()) {
        if (!it->is_object()) {
            problem("colors must be an object");
        } else {
            for (const SkinColorField& f : SkinColorFields()) {
                const auto c = it->find(f.name);
                if (c == it->end()) continue; // missing: default
                const auto parsed = c->is_string() ? ParseHexColor(c->get<std::string>()) : std::nullopt;
                if (parsed) s.*f.member = *parsed;
                else problem(std::string("colors.") + f.name + " must be #RRGGBB or #RRGGBBAA");
            }
            if (const auto ch = it->find("channels"); ch != it->end()) {
                if (!ch->is_array()) {
                    problem("colors.channels must be a list");
                } else {
                    for (std::size_t i = 0; i < std::min<std::size_t>(ch->size(), s.channelColors.size()); ++i) {
                        const auto parsed = (*ch)[i].is_string() ? ParseHexColor((*ch)[i].get<std::string>()) : std::nullopt;
                        if (parsed) s.channelColors[i] = *parsed;
                        else problem("colors.channels[" + std::to_string(i) + "] must be #RRGGBB");
                    }
                }
            }
        }
    }
    if (const auto it = root.find("sizes"); it != root.end()) {
        if (!it->is_object()) {
            problem("sizes must be an object");
        } else {
            for (const SkinSizeField& f : SkinSizeFields()) {
                const auto v = it->find(f.name);
                if (v == it->end()) continue;
                if (v->is_number() && std::isfinite(v->get<float>()) && v->get<float>() >= f.min && v->get<float>() <= f.max) s.*f.member = v->get<float>();
                else problem(std::string("sizes.") + f.name + " is out of range");
            }
            if (const auto rs = it->find("radiusScale"); rs != it->end()) {
                if (rs->is_number() && rs->get<float>() >= kMinRadiusScale && rs->get<float>() <= kMaxRadiusScale) s.radiusScale = rs->get<float>();
                else problem("sizes.radiusScale must be from 0 to 3");
            }
        }
    }
    if (const auto it = root.find("fonts"); it != root.end() && it->is_object()) {
        for (const char* key : {"regular", "bold"}) {
            const auto f = it->find(key);
            if (f == it->end()) continue;
            if (f->is_string() && FontNameOk(f->get<std::string>())) {
                (std::string(key) == "regular" ? s.fontRegular : s.fontBold) = f->get<std::string>();
            } else {
                problem(std::string("fonts.") + key + " must be a .ttf or .otf file name");
            }
        }
    }
    if (const auto it = root.find("images"); it != root.end()) {
        if (!it->is_object()) {
            problem("images must be an object");
        } else {
            for (const auto& [slot, v] : it->items()) {
                if (std::find_if(kSkinImageSlots.begin(), kSkinImageSlots.end(), [&](const char* n) { return slot == n; }) ==
                    kSkinImageSlots.end()) {
                    problem("images." + slot + " is not a panel that can have an image");
                    continue;
                }
                if (!v.is_object() || !v.contains("source") || !v["source"].is_string() || v["source"].get<std::string>().empty()) {
                    problem("images." + slot + " needs a source");
                    continue;
                }
                PanelImage img;
                img.source = v["source"].get<std::string>();
                if (img.source.find("..") != std::string::npos) {
                    problem("images." + slot + ".source must be inside the skin folder");
                    continue;
                }
                auto num = [&](const char* key, float lo, float hi, float& outV) {
                    if (!v.contains(key)) return;
                    if (v[key].is_number() && v[key].get<float>() >= lo && v[key].get<float>() <= hi) outV = v[key].get<float>();
                    else problem("images." + slot + "." + key + " is out of range");
                };
                num("opacity", 0.0f, 1.0f, img.opacity);
                num("blur", 0.0f, 64.0f, img.blur);
                num("scale", 0.1f, 8.0f, img.scale);
                if (v.contains("tint")) {
                    const auto t = v["tint"].is_string() ? ParseHexColor(v["tint"].get<std::string>()) : std::nullopt;
                    if (t) img.tint = *t;
                    else problem("images." + slot + ".tint must be #RRGGBB");
                }
                s.images[slot] = img;
            }
        }
    }
    return out;
}

SkinLoad LoadSkinFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        SkinLoad out;
        out.skin = DefaultSkin();
        out.problems.push_back("cannot read " + file.filename().string() + "; using the default skin");
        return out;
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return ParseSkin(text);
}

std::string WriteSkin(const Skin& s) {
    Json root;
    root["name"] = s.name;
    root["author"] = s.author;
    Json colors;
    for (const SkinColorField& f : SkinColorFields()) colors[f.name] = ColorToHex(s.*f.member);
    Json channels = Json::array();
    for (const ui::Color& c : s.channelColors) channels.push_back(ColorToHex(c));
    colors["channels"] = std::move(channels);
    root["colors"] = std::move(colors);
    Json sizes;
    for (const SkinSizeField& f : SkinSizeFields()) sizes[f.name] = s.*f.member;
    sizes["radiusScale"] = s.radiusScale;
    root["sizes"] = std::move(sizes);
    root["fonts"] = Json{{"regular", s.fontRegular}, {"bold", s.fontBold}};
    Json images = Json::object();
    for (const auto& [slot, img] : s.images) {
        images[slot] = Json{{"source", img.source}, {"opacity", img.opacity}, {"tint", ColorToHex(img.tint)},
                            {"blur", img.blur}, {"scale", img.scale}};
    }
    root["images"] = std::move(images);
    return root.dump(2) + "\n";
}

bool SaveSkinFile(const fs::path& file, const Skin& skin, std::string& error) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << WriteSkin(skin);
        if (!out) {
            error = "cannot write " + temp.string();
            return false;
        }
    }
    fs::rename(temp, file, ec);
    if (ec) {
        error = "cannot save " + file.string() + ": " + ec.message();
        return false;
    }
    return true;
}

// --- Contrast ---------------------------------------------------------------------

namespace {
double Channel(std::uint8_t v) {
    const double c = static_cast<double>(v) / 255.0;
    return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}
double Luminance(ui::Color c) { return 0.2126 * Channel(c.r) + 0.7152 * Channel(c.g) + 0.0722 * Channel(c.b); }
} // namespace

double ContrastRatio(ui::Color a, ui::Color b) {
    const double la = Luminance(a);
    const double lb = Luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

ui::Color MixColor(ui::Color a, ui::Color b, float t) {
    auto m = [t](std::uint8_t x, std::uint8_t y) {
        return static_cast<std::uint8_t>(std::lround(static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * t));
    };
    return {m(a.r, b.r), m(a.g, b.g), m(a.b, b.b), a.a};
}

ui::Color Brighten(ui::Color c, float t) { return MixColor(c, {255, 255, 255, c.a}, t); }
ui::Color Darken(ui::Color c, float t) { return MixColor(c, {0, 0, 0, c.a}, t); }

ui::Color BlendOver(ui::Color fg, ui::Color bg) {
    ui::Color c = MixColor(bg, fg, static_cast<float>(fg.a) / 255.0f);
    c.a = 255;
    return c;
}

ui::Color ClipBodyColor(const Skin& skin, ui::Color channel, bool hover) {
    return MixColor(skin.panelBody, channel, hover ? 0.46f : 0.36f);
}

std::vector<ContrastIssue> CheckContrast(const Skin& s) {
    struct Pair {
        const char* fg;
        ui::Color Skin::*fgm;
        const char* bg;
        ui::Color Skin::*bgm;
        double min;
    };
    // Text and secondary text: 4.5. Captions, root labels, pointers: 3.
    const Pair pairs[] = {
        {"text", &Skin::text, "toolbar", &Skin::toolbar, 4.5},
        {"text", &Skin::text, "browser", &Skin::browser, 4.5},
        {"text", &Skin::text, "panelHeader", &Skin::panelHeader, 4.5},
        {"text", &Skin::text, "panelBody", &Skin::panelBody, 4.5},
        {"text", &Skin::text, "rowAlt", &Skin::rowAlt, 4.5},
        {"text", &Skin::text, "rowSelected", &Skin::rowSelected, 4.5},
        {"text", &Skin::text, "well", &Skin::well, 4.5},
        {"text", &Skin::text, "face", &Skin::face, 4.5},
        {"text", &Skin::text, "tooltip", &Skin::tooltip, 4.5},
        {"textDim", &Skin::textDim, "toolbar", &Skin::toolbar, 4.5},
        {"textDim", &Skin::textDim, "browser", &Skin::browser, 4.5},
        {"textDim", &Skin::textDim, "panelHeader", &Skin::panelHeader, 4.5},
        {"textDim", &Skin::textDim, "panelBody", &Skin::panelBody, 4.5},
        {"textDim", &Skin::textDim, "well", &Skin::well, 4.5},
        {"textFaint", &Skin::textFaint, "toolbar", &Skin::toolbar, 3.0},
        {"textFaint", &Skin::textFaint, "browser", &Skin::browser, 3.0},
        {"textFaint", &Skin::textFaint, "panelHeader", &Skin::panelHeader, 3.0},
        {"textFaint", &Skin::textFaint, "panelBody", &Skin::panelBody, 3.0},
        {"textOnColor", &Skin::textOnColor, "accent", &Skin::accent, 4.5},
        {"textOnColor", &Skin::textOnColor, "good", &Skin::good, 4.5},
        {"textOnColor", &Skin::textOnColor, "warning", &Skin::warning, 4.5},
        {"textOnColor", &Skin::textOnColor, "danger", &Skin::danger, 4.5},
        {"tick", &Skin::tick, "face", &Skin::face, 3.0},
        {"keyRootLabel", &Skin::keyRootLabel, "keyWhite", &Skin::keyWhite, 3.0},
        {"playhead", &Skin::playhead, "panelBody", &Skin::panelBody, 3.0},
        {"accent", &Skin::accent, "panelBody", &Skin::panelBody, 3.0},
    };
    std::vector<ContrastIssue> issues;
    for (const Pair& p : pairs) {
        const double r = ContrastRatio(s.*p.fgm, s.*p.bgm);
        if (r < p.min) issues.push_back({p.fg, p.bg, r, p.min});
    }
    for (std::size_t i = 0; i < s.channelColors.size(); ++i) {
        const double r = ContrastRatio(s.clipLabelText, s.channelColors[i]);
        if (r < 4.5) issues.push_back({"clipLabelText", "channels[" + std::to_string(i) + "]", r, 4.5});
        // Waveforms and pattern previews on the clip's body.
        const ui::Color body = ClipBodyColor(s, s.channelColors[i], false);
        const double ink = ContrastRatio(BlendOver(s.clipContent, body), body);
        if (ink < 3.0) issues.push_back({"clipContent", "clip body " + std::to_string(i), ink, 3.0});
    }
    return issues;
}

// --- Folder -----------------------------------------------------------------------

fs::path DefaultSkinFolder() {
    fs::path base;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = xdg;
    } else if (const char* home = std::getenv("HOME")) {
        base = fs::path(home) / ".config";
    } else {
        return {};
    }
    return base / "rgs-daw" / "skins";
}

std::string SkinFileName(const std::string& name) {
    std::string out;
    for (char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (std::isalnum(u)) out += static_cast<char>(std::tolower(u));
        else if ((c == ' ' || c == '-' || c == '_') && !out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return (out.empty() ? "skin" : out) + ".json";
}

// --- Library -----------------------------------------------------------------------

void SkinLibrary::Refresh(const fs::path& folder) {
    entries_.clear();
    for (const Skin& s : PremadeSkins()) entries_.push_back({s, {}, {}, true});
    std::error_code ec;
    if (folder.empty() || !fs::is_directory(folder, ec)) return;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        if (e.path().extension() == ".json") files.push_back(e.path());
    }
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files) {
        SkinLoad loaded = LoadSkinFile(f);
        if (Find(loaded.skin.name) != nullptr) loaded.skin.name = f.stem().string(); // keep names unique
        entries_.push_back({loaded.skin, f, loaded.problems, false});
    }
}

const SkinLibrary::Entry* SkinLibrary::Find(const std::string& name) const {
    for (const Entry& e : entries_) {
        if (e.skin.name == name) return &e;
    }
    return nullptr;
}

bool SkinLibrary::SaveUser(const fs::path& folder, const Skin& skin, std::string& error) {
    if (IsPremade(skin.name)) {
        error = "\"" + skin.name + "\" is a premade skin; save under a new name";
        return false;
    }
    if (skin.name.empty()) {
        error = "a skin needs a name";
        return false;
    }
    if (!SaveSkinFile(folder / SkinFileName(skin.name), skin, error)) return false;
    Refresh(folder);
    return true;
}

bool SkinLibrary::RemoveUser(const std::string& name, std::string& error) {
    const Entry* e = Find(name);
    if (e == nullptr) {
        error = "no skin called " + name;
        return false;
    }
    if (e->premade) {
        error = "premade skins can't be deleted";
        return false;
    }
    std::error_code ec;
    const fs::path file = e->file;
    const fs::path folder = file.parent_path();
    if (!fs::remove(file, ec) || ec) {
        error = "cannot delete " + file.string();
        return false;
    }
    Refresh(folder);
    return true;
}

bool SkinLibrary::RenameUser(const fs::path& folder, const std::string& from, const std::string& to, std::string& error) {
    const Entry* e = Find(from);
    if (e == nullptr || e->premade) {
        error = e == nullptr ? "no skin called " + from : "premade skins can't be renamed";
        return false;
    }
    if (to.empty() || Find(to) != nullptr) {
        error = to.empty() ? "a skin needs a name" : "there is already a skin called " + to;
        return false;
    }
    Skin renamed = e->skin;
    renamed.name = to;
    const fs::path oldFile = e->file;
    if (!SaveSkinFile(folder / SkinFileName(to), renamed, error)) return false;
    std::error_code ec;
    if (oldFile != folder / SkinFileName(to)) fs::remove(oldFile, ec);
    Refresh(folder);
    return true;
}

} // namespace rgsdaw::app
