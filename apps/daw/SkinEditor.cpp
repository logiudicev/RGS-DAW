// The skin editor (F10): a floating window over the app for choosing and
// editing skins. Every edit shows live behind it; nothing is written until
// Save. Premade skins are saved as a copy.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rgsdaw::app {

namespace fs = std::filesystem;

namespace {

// The colour picker shows real colours whatever the skin: white and black for
// the saturation/value square, a neutral checkerboard behind alpha.
constexpr ui::Color kPickWhite{255, 255, 255, 255}; // colour-picker literal
constexpr ui::Color kPickBlack{0, 0, 0, 255};       // colour-picker literal
constexpr ui::Color kPickClear{0, 0, 0, 0};         // colour-picker literal
constexpr ui::Color kCheckDark{90, 90, 90, 255};    // colour-picker literal
constexpr ui::Color kCheckLight{160, 160, 160, 255}; // colour-picker literal

ui::Color Lighter(ui::Color c, float t) { return Brighten(c, t); }
ui::Color Darker(ui::Color c, float t) { return Darken(c, t); }

std::string Fixed(float v, int decimals) {
    char t[32];
    std::snprintf(t, sizeof(t), "%.*f", decimals, static_cast<double>(v));
    return t;
}

const char* TabName(SkinEditorTab t) {
    switch (t) {
    case SkinEditorTab::Colors: return "Colours";
    case SkinEditorTab::Sizes: return "Sizes";
    case SkinEditorTab::Images: return "Images";
    case SkinEditorTab::Check: return "Check";
    }
    return "";
}

const char* SlotTitle(const std::string& slot) {
    if (slot == "toolbar") return "Toolbar";
    if (slot == "browser") return "Browser";
    if (slot == "panels") return "Channel Rack and Piano Roll";
    if (slot == "playlist") return "Playlist";
    if (slot == "mixer") return "Mixer";
    if (slot == "statusBar") return "Status bar";
    return slot.c_str();
}

std::string SourceTitle(const std::string& source) {
    if (source.empty()) return "None";
    if (source.rfind("texture:", 0) == 0) {
        std::string t = source.substr(8);
        if (!t.empty()) t[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(t[0])));
        return t + " texture";
    }
    return fs::path(source).filename().string();
}

} // namespace

void DawApp::SkinEditorApply() {
    ShowSkin(skinEditor_.model.Working());
}

void DawApp::ToggleSkinEditor() {
    SkinEditorState& ed = skinEditor_;
    ed.open = !ed.open;
    if (ed.open) {
        // Reopening resumes unsaved edits to the skin that is showing.
        const bool resume = ed.model.Dirty() && ed.model.Working().name == theme::Sk().name;
        if (!resume) {
            const SkinLibrary::Entry* e = skins_.Find(theme::Sk().name);
            ed.model.Begin(e != nullptr ? e->skin : theme::Sk(), e == nullptr || e->premade);
        }
        if (ed.color < 0) ed.color = ed.model.ColorIndexOf("accent");
        ed.confirm.clear();
        // Show the selected colour (list rows are 30 px; leave two rows above it).
        if (ed.tab == SkinEditorTab::Colors) ed.listScroll = std::max(0.0f, static_cast<float>(ed.color - 2) * 30.0f * scale_);
    }
    DamageAll();
}

void DawApp::SkinEditorSwitch(const std::string& name) {
    SkinEditorState& ed = skinEditor_;
    if (ed.model.Dirty() && ed.confirm != "switch:" + name) {
        ed.confirm = "switch:" + name;
        pluginNote_ = "Unsaved skin changes - click " + name + " again to discard them";
        DamageAll();
        return;
    }
    ed.confirm.clear();
    ApplySkin(name, true);
    const SkinLibrary::Entry* e = skins_.Find(theme::Sk().name);
    if (e != nullptr) ed.model.Begin(e->skin, e->premade);
    DamageAll();
}

void DawApp::SkinEditorSave() {
    SkinEditorState& ed = skinEditor_;
    if (ed.model.EditingPremade()) {
        SkinEditorSaveAs();
        return;
    }
    Skin skin = ed.model.Working();
    std::string error;
    if (!skins_.SaveUser(skinFolder_, skin, error)) {
        skinNote_ = "Skin not saved: " + error;
    } else {
        ed.model.MarkSaved(skin.name);
        pluginNote_ = "Saved skin " + skin.name;
    }
    DamageAll();
}

void DawApp::SkinEditorSaveAs() {
    const std::string suggested = skinEditor_.model.SaveName(skins_);
    picker_.OpenText("Save skin as", suggested, [this](const std::string& typed) {
        std::string name = typed;
        name.erase(0, name.find_first_not_of(' '));
        name.erase(name.find_last_not_of(' ') + 1);
        if (name.empty()) return;
        if (IsPremade(name)) {
            skinNote_ = "\"" + name + "\" is a premade skin; choose another name";
            DamageAll();
            return;
        }
        Skin skin = skinEditor_.model.Working();
        // Images next to a premade skin live in the app folder; keep them reachable.
        if (activeSkinFolder_ != skinFolder_) {
            for (auto& [slot, img] : skin.images) {
                if (img.source.rfind("texture:", 0) != 0 && !fs::path(img.source).is_absolute()) {
                    img.source = (activeSkinFolder_ / img.source).string();
                }
            }
        }
        skin.name = name;
        std::string error;
        if (!skins_.SaveUser(skinFolder_, skin, error)) {
            skinNote_ = "Skin not saved: " + error;
        } else {
            skinEditor_.model.Begin(skin, false);
            ApplySkin(name, true);
            pluginNote_ = "Saved skin " + name;
        }
        DamageAll();
    });
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::SkinEditorRename() {
    const SkinLibrary::Entry* e = skins_.Find(skinEditor_.model.Original().name);
    if (e == nullptr || e->premade) return;
    const std::string from = e->skin.name;
    picker_.OpenText("Rename skin", from, [this, from](const std::string& typed) {
        std::string to = typed;
        to.erase(0, to.find_first_not_of(' '));
        to.erase(to.find_last_not_of(' ') + 1);
        if (to.empty() || to == from) return;
        std::string error;
        if (IsPremade(to) || !skins_.RenameUser(skinFolder_, from, to, error)) {
            skinNote_ = "Skin not renamed: " + (error.empty() ? "\"" + to + "\" is a premade skin" : error);
        } else {
            Skin working = skinEditor_.model.Working();
            const bool dirty = skinEditor_.model.Dirty();
            const SkinLibrary::Entry* renamed = skins_.Find(to);
            skinEditor_.model.Begin(renamed != nullptr ? renamed->skin : working, false);
            if (dirty) {
                working.name = to;
                // Keep the unsaved edits on top of the renamed skin.
                SkinEditorModel& m = skinEditor_.model;
                m.Begin(m.Original(), false);
                for (int i = 0; i < m.ColorCount(); ++i) {
                    SkinEditorModel tmp;
                    tmp.Begin(working, false);
                    m.SetColor(i, tmp.GetColor(i));
                }
            }
            settings_.skin = to;
            std::string serr;
            model::SaveUserSettings(settingsFile_, settings_, serr);
            ApplySkin(to, false);
            pluginNote_ = "Renamed skin to " + to;
        }
        DamageAll();
    });
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::SkinEditorDelete() {
    SkinEditorState& ed = skinEditor_;
    const SkinLibrary::Entry* e = skins_.Find(ed.model.Original().name);
    if (e == nullptr || e->premade) return;
    const std::string name = e->skin.name;
    if (ed.confirm != "delete:" + name) {
        ed.confirm = "delete:" + name;
        pluginNote_ = "Click Delete again to delete " + name;
        DamageAll();
        return;
    }
    ed.confirm.clear();
    std::string error;
    if (!skins_.RemoveUser(name, error)) {
        skinNote_ = "Skin not deleted: " + error;
    } else {
        ApplySkin("Default", true);
        ed.model.Begin(theme::Sk(), true);
        pluginNote_ = "Deleted skin " + name;
    }
    DamageAll();
}

void DawApp::SkinEditorExport() {
    const Skin skin = skinEditor_.model.Working();
    const char* home = std::getenv("HOME");
    const fs::path suggested = fs::path(home != nullptr ? home : ".") / (fs::path(SkinFileName(skin.name)).stem().string() + ".rgsskin");
    AskForFile(true, "Export skin", suggested.string(), [this, skin](const std::string& path) {
        std::string error;
        const fs::path out = fs::path(path).extension().empty() ? fs::path(path + ".rgsskin") : fs::path(path);
        if (ExportSkinPackage(skin, activeSkinFolder_, out, error)) pluginNote_ = "Exported skin to " + out.string();
        else skinNote_ = "Skin not exported: " + error;
        DamageAll();
    });
}

void DawApp::SkinEditorImport() {
    const char* home = std::getenv("HOME");
    AskForFile(false, "Import skin (.rgsskin or .json)", home != nullptr ? std::string(home) + "/" : "", [this](const std::string& path) {
        std::vector<std::string> problems;
        std::optional<Skin> skin = ImportSkinPackage(path, skinFolder_, problems);
        if (!skin) {
            skinNote_ = "Skin not imported: " + (problems.empty() ? std::string("unreadable") : problems.front());
            DamageAll();
            return;
        }
        if (IsPremade(skin->name) || skins_.Find(skin->name) != nullptr) skin->name = UniqueSkinName(skins_, skin->name);
        std::string error;
        if (!skins_.SaveUser(skinFolder_, *skin, error)) {
            skinNote_ = "Skin not imported: " + error;
        } else {
            ApplySkin(skin->name, true);
            skinEditor_.model.Begin(theme::Sk(), false);
            pluginNote_ = "Imported skin " + skin->name;
            if (!problems.empty()) skinNote_ = "Imported with problems: " + problems.front();
        }
        DamageAll();
    });
}

void DawApp::SkinEditorUseImageFile(const std::string& slot, const fs::path& file) {
    // Copy the picture next to the user's skins so the skin keeps working if
    // the original moves; premade skins are saved as a copy anyway.
    std::error_code ec;
    const fs::path dest = skinFolder_ / "images" / file.filename();
    fs::create_directories(dest.parent_path(), ec);
    if (fs::absolute(file, ec) != fs::absolute(dest, ec)) fs::copy_file(file, dest, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        skinNote_ = "Cannot use " + file.filename().string() + ": " + ec.message();
        DamageAll();
        return;
    }
    PanelImage img = skinEditor_.model.Image(slot) != nullptr ? *skinEditor_.model.Image(slot) : PanelImage{};
    img.source = dest.string(); // absolute until saved; the skin folder may differ from a premade's
    if (img.opacity <= 0.0f) img.opacity = 0.15f;
    skinEditor_.model.SetImage(slot, img);
    SkinEditorApply();
}

void DawApp::SkinEditorChooseSource(const std::string& slot) {
    for (std::size_t i = 0; i < kSkinImageSlots.size(); ++i) {
        if (slot == kSkinImageSlots[i]) skinEditor_.imageSlot = static_cast<int>(i); // the tint picker follows
    }
    std::vector<PickerItem> items;
    items.push_back({"None", "no image", [this, slot] {
                         skinEditor_.model.SetImage(slot, {});
                         SkinEditorApply();
                     }});
    for (const char* tex : kBuiltInTextures) {
        const std::string source = std::string("texture:") + tex;
        items.push_back({SourceTitle(source), "built in", [this, slot, source] {
                             PanelImage img = skinEditor_.model.Image(slot) != nullptr ? *skinEditor_.model.Image(slot) : PanelImage{};
                             img.source = source;
                             skinEditor_.model.SetImage(slot, img);
                             SkinEditorApply();
                         }});
    }
    // Pictures already in the skin folder.
    std::error_code ec;
    for (const fs::path& dir : {skinFolder_ / "images", activeSkinFolder_ / "images"}) {
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& entry : fs::recursive_directory_iterator(dir, ec)) {
            const std::string ext = entry.path().extension().string();
            if (ext != ".png" && ext != ".jpg" && ext != ".jpeg" && ext != ".PNG" && ext != ".JPG") continue;
            const fs::path file = entry.path();
            items.push_back({file.filename().string(), "picture", [this, slot, file] { SkinEditorUseImageFile(slot, file); }});
        }
    }
    items.push_back({"Choose a picture...", "PNG or JPG", [this, slot] {
                         AskForFile(false, "Choose a PNG or JPG picture", std::getenv("HOME") != nullptr ? std::string(std::getenv("HOME")) + "/" : "",
                                    [this, slot](const std::string& path) { SkinEditorUseImageFile(slot, path); });
                     }});
    picker_.Open(std::string("Background for ") + SlotTitle(slot), std::move(items));
    SDL_StartTextInput(window_);
    DamageAll();
}

void DawApp::SkinEditorChooseFont(bool bold) {
    std::vector<PickerItem> items;
    std::error_code ec;
    std::vector<fs::path> dirs{AssetsDir() / "fonts", skinFolder_};
    for (const fs::path& dir : dirs) {
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            const std::string ext = entry.path().extension().string();
            if (ext != ".ttf" && ext != ".otf") continue;
            const std::string name = entry.path().filename().string();
            items.push_back({name, dir == skinFolder_ ? "skin folder" : "built in", [this, bold, name] {
                                 const Skin& w = skinEditor_.model.Working();
                                 skinEditor_.model.SetFonts(bold ? w.fontRegular : name, bold ? name : w.fontBold);
                                 SkinEditorApply();
                             }});
        }
    }
    picker_.Open(bold ? "Bold font" : "Regular font", std::move(items));
    SDL_StartTextInput(window_);
    DamageAll();
}

// --- File dialogs ------------------------------------------------------------

void DawApp::AskForFile(bool save, const std::string& title, const std::string& suggested,
                        std::function<void(const std::string&)> done) {
    {
        std::lock_guard<std::mutex> lock(fileDialogMutex_);
        fileDialogDone_ = std::move(done);
        fileDialogResult_.reset();
        fileDialogTitle_ = title;
        fileDialogSuggested_ = suggested;
    }
    auto callback = [](void* user, const char* const* files, int) {
        auto* app = static_cast<DawApp*>(user);
        {
            std::lock_guard<std::mutex> lock(app->fileDialogMutex_);
            if (files == nullptr) app->fileDialogResult_ = std::string(); // no dialog here: ask for a path
            else if (files[0] == nullptr) app->fileDialogDone_ = nullptr;  // cancelled
            else app->fileDialogResult_ = std::string(files[0]);
        }
        app->WakeUi();
    };
    if (std::getenv("RGSDAW_NO_FILE_DIALOG") != nullptr) {
        callback(this, nullptr, 0);
        return;
    }
    const std::string location = suggested;
    if (save) SDL_ShowSaveFileDialog(callback, this, window_, nullptr, 0, location.empty() ? nullptr : location.c_str());
    else SDL_ShowOpenFileDialog(callback, this, window_, nullptr, 0, location.empty() ? nullptr : location.c_str(), false);
}

// The same for a folder (falls back to typing its path, as AskForFile does).
void DawApp::AskForFolder(const std::string& title, const std::string& suggested, std::function<void(const std::string&)> done) {
    {
        std::lock_guard<std::mutex> lock(fileDialogMutex_);
        fileDialogDone_ = std::move(done);
        fileDialogResult_.reset();
        fileDialogTitle_ = title;
        fileDialogSuggested_ = suggested;
    }
    auto callback = [](void* user, const char* const* files, int) {
        auto* app = static_cast<DawApp*>(user);
        {
            std::lock_guard<std::mutex> lock(app->fileDialogMutex_);
            if (files == nullptr) app->fileDialogResult_ = std::string();
            else if (files[0] == nullptr) app->fileDialogDone_ = nullptr;
            else app->fileDialogResult_ = std::string(files[0]);
        }
        app->WakeUi();
    };
    if (std::getenv("RGSDAW_NO_FILE_DIALOG") != nullptr) {
        callback(this, nullptr, 0);
        return;
    }
    const std::string location = suggested;
    SDL_ShowOpenFolderDialog(callback, this, window_, location.empty() ? nullptr : location.c_str(), false);
}

void DawApp::PollFileDialog() {
    std::function<void(const std::string&)> done;
    std::string result, title, suggested;
    {
        std::lock_guard<std::mutex> lock(fileDialogMutex_);
        if (!fileDialogResult_ || !fileDialogDone_) return;
        result = *fileDialogResult_;
        done = std::move(fileDialogDone_);
        fileDialogDone_ = nullptr;
        fileDialogResult_.reset();
        title = fileDialogTitle_;
        suggested = fileDialogSuggested_;
    }
    if (!result.empty()) {
        done(result);
        return;
    }
    // No system dialog: type the path instead.
    picker_.OpenText(title + " - path", suggested, [done](const std::string& typed) {
        std::string t = typed;
        t.erase(0, t.find_first_not_of(' '));
        t.erase(t.find_last_not_of(' ') + 1);
        if (t.empty()) return;
        // "~/x" and bare names are relative to the home folder.
        const char* home = std::getenv("HOME");
        const fs::path base = home != nullptr ? fs::path(home) : fs::current_path();
        if (t == "~" || t.rfind("~/", 0) == 0) t = (base / t.substr(t.size() > 1 ? 2 : 1)).string();
        else if (fs::path(t).is_relative()) t = (base / t).string();
        done(t);
    });
    SDL_StartTextInput(window_);
    DamageAll();
}

// --- Drawing -----------------------------------------------------------------

void DawApp::DrawSkinColorPicker(ui::Painter& p, const ui::Rect& r, ui::Color current, std::function<void(ui::Color)> set,
                                 std::function<ui::Color()> reset) {
    SkinEditorState& ed = skinEditor_;
    const float s = scale_;
    const float line = std::max(1.0f, std::round(s));
    // Keep the hue while the colour is grey (hue would read as 0).
    if (!(current == ed.hsvFor)) {
        const Hsv h = ToHsv(current);
        ed.hsv.s = h.s;
        ed.hsv.v = h.v;
        if (h.s > 0.0f && h.v > 0.0f) ed.hsv.h = h.h;
        ed.hsvFor = current;
    }
    const Hsv hsv = ed.hsv;
    const float barH = std::round(14 * s);
    const float gapY = std::round(10 * s);
    const float svH = std::max(std::round(60 * s), r.h - 2 * barH - 3 * gapY - std::round(34 * s) - std::round(30 * s));
    const ui::Rect sv{r.x, r.y, r.w, std::min(svH, std::round(200 * s))};
    const ui::Rect hue{r.x, sv.Bottom() + gapY, r.w, barH};
    const ui::Rect alpha{r.x, hue.Bottom() + gapY, r.w, barH};
    const ui::Rect hexR{r.x, alpha.Bottom() + gapY, std::round(r.w * 0.58f), std::round(30 * s)};
    const ui::Rect resetR{hexR.Right() + std::round(8 * s), hexR.y, r.Right() - hexR.Right() - std::round(8 * s), hexR.h};

    // Saturation (x) and value (y) for the current hue.
    const ui::Color pure = FromHsv({hsv.h, 1, 1}, 255);
    p.FillGradientH(sv, kPickWhite, pure);
    p.FillGradientV(sv, kPickClear, kPickBlack);
    p.StrokeRound(sv, 0, line, theme::Sk().border);
    const ui::Point knob{sv.x + hsv.s * sv.w, sv.y + (1 - hsv.v) * sv.h};
    const bool svActive = pointer_.StateOf(ui::MakeWidgetId(kWSkinSV)) != ui::ControlState::Normal;
    p.Circle(knob, std::round((svActive ? 9.0f : 7.0f) * s), kPickWhite);
    p.Circle(knob, std::round((svActive ? 7.0f : 5.0f) * s), {current.r, current.g, current.b, 255});
    const std::uint8_t a = current.a;
    auto setHsv = [this, set, a](Hsv h) {
        skinEditor_.hsv = h;
        const ui::Color c = FromHsv(h, a);
        skinEditor_.hsvFor = c;
        set(c);
    };
    Interact(ui::MakeWidgetId(kWSkinSV), sv, [this, sv, setHsv](const ui::PointerEvent& e) {
        if (e.kind != ui::PointerEventKind::Click && e.kind != ui::PointerEventKind::DragStart && e.kind != ui::PointerEventKind::Drag) return;
        Hsv h = skinEditor_.hsv;
        h.s = std::clamp((e.position.x - sv.x) / sv.w, 0.0f, 1.0f);
        h.v = 1.0f - std::clamp((e.position.y - sv.y) / sv.h, 0.0f, 1.0f);
        setHsv(h);
    });

    // Hue bar: six gradient segments.
    for (int i = 0; i < 6; ++i) {
        const float x0 = std::round(hue.x + hue.w * static_cast<float>(i) / 6.0f);
        const float x1 = std::round(hue.x + hue.w * static_cast<float>(i + 1) / 6.0f);
        p.FillGradientH({x0, hue.y, x1 - x0, hue.h}, FromHsv({static_cast<float>(i) * 60.0f, 1, 1}, 255),
                        FromHsv({static_cast<float>(i + 1) * 60.0f, 1, 1}, 255));
    }
    const float hx = hue.x + hsv.h / 360.0f * hue.w;
    const float hxW = pointer_.StateOf(ui::MakeWidgetId(kWSkinHue)) != ui::ControlState::Normal ? 4.0f : 3.0f;
    p.FillRound({std::round(hx - hxW * s), hue.y - std::round(3 * s), std::round(2 * hxW * s), hue.h + std::round(6 * s)}, 2 * s, kPickWhite);
    Interact(ui::MakeWidgetId(kWSkinHue), hue.Inset(-std::round(4 * s)), [this, hue, setHsv](const ui::PointerEvent& e) {
        if (e.kind != ui::PointerEventKind::Click && e.kind != ui::PointerEventKind::DragStart && e.kind != ui::PointerEventKind::Drag) return;
        Hsv h = skinEditor_.hsv;
        h.h = std::clamp((e.position.x - hue.x) / hue.w, 0.0f, 0.9999f) * 360.0f;
        setHsv(h);
    });

    // Alpha bar over a checkerboard.
    const float cell = std::round(7 * s);
    for (float cx = alpha.x; cx < alpha.Right(); cx += cell) {
        for (int row = 0; row < 2; ++row) {
            const bool dark = (static_cast<int>((cx - alpha.x) / cell) + row) % 2 == 0;
            p.Fill({cx, alpha.y + static_cast<float>(row) * alpha.h * 0.5f, std::min(cell, alpha.Right() - cx), alpha.h * 0.5f},
                   dark ? kCheckDark : kCheckLight);
        }
    }
    p.FillGradientH(alpha, {current.r, current.g, current.b, 0}, {current.r, current.g, current.b, 255});
    const float ax = alpha.x + static_cast<float>(a) / 255.0f * alpha.w;
    const float axW = pointer_.StateOf(ui::MakeWidgetId(kWSkinAlpha)) != ui::ControlState::Normal ? 4.0f : 3.0f;
    p.FillRound({std::round(ax - axW * s), alpha.y - std::round(3 * s), std::round(2 * axW * s), alpha.h + std::round(6 * s)}, 2 * s, kPickWhite);
    Interact(ui::MakeWidgetId(kWSkinAlpha), alpha.Inset(-std::round(4 * s)), [alpha, set, current](const ui::PointerEvent& e) {
        if (e.kind != ui::PointerEventKind::Click && e.kind != ui::PointerEventKind::DragStart && e.kind != ui::PointerEventKind::Drag) return;
        ui::Color c = current;
        c.a = static_cast<std::uint8_t>(std::lround(std::clamp((e.position.x - alpha.x) / alpha.w, 0.0f, 1.0f) * 255.0f));
        set(c);
    });

    // Hex value (click to type) and reset.
    const ui::WidgetId hexId = ui::MakeWidgetId(kWSkinButton, 900);
    Interact(hexId, hexR, [this, set, current](const ui::PointerEvent& e) {
        if (e.kind != ui::PointerEventKind::Click) return;
        picker_.OpenText("Colour (#RRGGBB or #RRGGBBAA)", ColorToHex(current), [this, set](const std::string& typed) {
            std::string t = typed;
            if (!t.empty() && t[0] != '#') t = "#" + t;
            if (const auto c = ParseHexColor(t)) set(*c);
            else skinNote_ = "\"" + typed + "\" is not a colour like #FF6B3D";
            DamageAll();
        });
        SDL_StartTextInput(window_);
        DamageAll();
    });
    const ui::ControlState hs = pointer_.StateOf(hexId);
    p.FillRound(hexR, 6 * s, hs == ui::ControlState::Pressed ? theme::Sk().wellPressed : (hs == ui::ControlState::Hover ? theme::Sk().wellHover : theme::Sk().well));
    const float sw = hexR.h - std::round(12 * s);
    p.FillRound({hexR.x + std::round(6 * s), hexR.y + std::round(6 * s), sw, sw}, 3 * s, {current.r, current.g, current.b, 255});
    regular_->Draw(list_, {hexR.x + sw + std::round(14 * s), CentredY(hexR, *regular_)}, ColorToHex(current), theme::Sk().text);
    const ui::WidgetId resetId = ui::MakeWidgetId(kWSkinButton, 901);
    Interact(resetId, resetR, [set, reset](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) set(reset());
    });
    const ui::ControlState rs = pointer_.StateOf(resetId);
    p.FillRound(resetR, 6 * s, rs == ui::ControlState::Pressed ? theme::Sk().facePressed : (rs == ui::ControlState::Hover ? theme::Sk().faceHover : theme::Sk().face));
    const std::string rl = FitText(*small_, "Default", resetR.w - 8 * s);
    small_->Draw(list_, {std::round(resetR.x + (resetR.w - small_->Measure(rl)) * 0.5f), CentredY(resetR, *small_)}, rl, theme::Sk().text);
}

void DawApp::DrawSkinEditor(ui::Painter& p) {
    SkinEditorState& ed = skinEditor_;
    SkinEditorModel& m = ed.model;
    const float s = scale_;
    const float W = static_cast<float>(pixelWidth_), H = static_cast<float>(pixelHeight_);
    const float line = std::max(1.0f, std::round(s));
    const float margin = std::round(12 * s);
    const float bw = std::min(W - 2 * margin, std::round(920 * s));
    const float bh = std::min(H - 2 * margin, std::round(640 * s));
    float bx = std::round((W - bw) * 0.5f + ed.offsetX * s);
    float by = std::round((H - bh) * 0.5f + ed.offsetY * s);
    bx = std::clamp(bx, 0.0f, std::max(0.0f, W - bw));
    by = std::clamp(by, 0.0f, std::max(0.0f, H - bh));
    const ui::Rect box{bx, by, bw, bh};
    const float radius = std::round(10 * s);

    p.Shadow(box, radius, std::round(28 * s), theme::Sk().shadow, std::round(10 * s));
    p.FillRound(box, radius, theme::Sk().card);
    p.StrokeRound(box, radius, line, theme::Sk().border);
    // The window swallows clicks and wheel so nothing behind it reacts.
    Interact(ui::MakeWidgetId(kWSkinWindow), box, [](const ui::PointerEvent&) {});

    // Shared little button.
    auto button = [&](std::uint32_t idx, const ui::Rect& r, const std::string& label, bool enabled, bool primary,
                      std::function<void()> act) {
        const ui::WidgetId id = ui::MakeWidgetId(kWSkinButton, idx);
        if (enabled) {
            Interact(id, r, [act](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) act();
            });
        }
        const ui::ControlState cs = enabled ? pointer_.StateOf(id) : ui::ControlState::Normal;
        ui::Color bg;
        if (primary && enabled) {
            bg = cs == ui::ControlState::Pressed ? Darker(theme::Sk().accent, 0.15f) : (cs == ui::ControlState::Hover ? Lighter(theme::Sk().accent, 0.12f) : theme::Sk().accent);
        } else {
            bg = cs == ui::ControlState::Pressed ? theme::Sk().facePressed : (cs == ui::ControlState::Hover ? theme::Sk().faceHover : theme::Sk().face);
            if (!enabled) bg = theme::Sk().well;
        }
        p.FillRound(r, std::round(6 * s), bg);
        const std::string text = FitText(*small_, label, r.w - std::round(12 * s));
        const ui::Color fg = !enabled ? theme::Sk().textFaint : (primary ? theme::Sk().textOnColor : theme::Sk().text);
        smallBold_->Draw(list_, {std::round(r.x + (r.w - smallBold_->Measure(text)) * 0.5f), CentredY(r, *smallBold_)}, text, fg);
    };
    auto slider = [&](std::uint32_t idx, const ui::Rect& r, float value, float lo, float hi, float def, bool deferImages,
                      std::function<void(float)> setValue) {
        const ui::WidgetId id = ui::MakeWidgetId(kWSkinSlider, idx);
        const float t = hi > lo ? std::clamp((value - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
        const ui::ControlState cs = pointer_.StateOf(id);
        const float trackH = std::round(4 * s);
        const ui::Rect track{r.x, std::round(r.y + (r.h - trackH) * 0.5f), r.w, trackH};
        p.FillRound(track, trackH * 0.5f, theme::Sk().well);
        p.FillRound({track.x, track.y, std::max(trackH, t * track.w), trackH}, trackH * 0.5f, theme::Sk().accent);
        const float kr = std::round((cs == ui::ControlState::Normal ? 6.0f : 7.0f) * s);
        p.Circle({track.x + t * track.w, track.y + trackH * 0.5f}, kr, cs == ui::ControlState::Pressed ? theme::Sk().facePressed : theme::Sk().tick);
        Interact(id, r, [this, r, lo, hi, def, deferImages, setValue](const ui::PointerEvent& e) {
            auto at = [&](float x) { return lo + std::clamp((x - r.x) / r.w, 0.0f, 1.0f) * (hi - lo); };
            switch (e.kind) {
            case ui::PointerEventKind::DoubleClick: setValue(def); break;
            case ui::PointerEventKind::Click: setValue(at(e.position.x)); break;
            case ui::PointerEventKind::DragStart:
                deferPanelImages_ = deferImages;
                setValue(at(e.position.x));
                break;
            case ui::PointerEventKind::Drag: setValue(at(e.position.x)); break;
            case ui::PointerEventKind::DragEnd:
                deferPanelImages_ = false;
                SkinEditorApply();
                break;
            default: break;
            }
        });
    };

    // --- Title bar: drag to move; name; Revert / Save; close.
    const float titleH = std::round(46 * s);
    const ui::Rect title{box.x, box.y, box.w, titleH};
    Interact(ui::MakeWidgetId(kWSkinTitle), title, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::DragStart) {
            skinEditor_.dragFromX = skinEditor_.offsetX;
            skinEditor_.dragFromY = skinEditor_.offsetY;
        }
        if (e.kind == ui::PointerEventKind::Drag) {
            skinEditor_.offsetX = skinEditor_.dragFromX + e.dx / scale_;
            skinEditor_.offsetY = skinEditor_.dragFromY + e.dy / scale_;
            DamageAll();
        }
    });
    float tx = box.x + std::round(18 * s);
    tx += bold_->Draw(list_, {tx, CentredY(title, *bold_)}, "Skins", theme::Sk().text) + std::round(14 * s);
    std::string state = m.Working().name;
    if (m.EditingPremade()) state += "  -  premade, saves as a copy";
    if (m.Dirty()) state += "  -  unsaved";
    const float closeW = std::round(30 * s);
    const float btnW = std::round(96 * s), btnH = std::round(30 * s);
    const ui::Rect closeR{box.Right() - closeW - std::round(10 * s), title.y + std::round((titleH - closeW) * 0.5f), closeW, closeW};
    const ui::Rect saveR{closeR.x - btnW - std::round(12 * s), title.y + std::round((titleH - btnH) * 0.5f), btnW, btnH};
    const ui::Rect revertR{saveR.x - btnW - std::round(8 * s), saveR.y, btnW, btnH};
    small_->Draw(list_, {tx, CentredY(title, *small_)}, FitText(*small_, state, revertR.x - tx - 12 * s), m.Dirty() ? theme::Sk().warning : theme::Sk().textDim);
    button(1, revertR, "Revert", m.Dirty(), false, [this] {
        skinEditor_.model.Revert();
        SkinEditorApply();
    });
    button(2, saveR, m.EditingPremade() ? "Save as..." : "Save", m.Dirty() || m.EditingPremade(), m.Dirty(), [this] { SkinEditorSave(); });
    const ui::WidgetId closeId = ui::MakeWidgetId(kWSkinButton, 3);
    Interact(closeId, closeR, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) ToggleSkinEditor();
    });
    const ui::ControlState ccs = pointer_.StateOf(closeId);
    if (ccs != ui::ControlState::Normal) p.FillRound(closeR, 6 * s, ccs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
    {
        const float c = std::round(5 * s);
        const ui::Point mid{closeR.x + closeR.w * 0.5f, closeR.y + closeR.h * 0.5f};
        const ui::Color xc = ccs == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text;
        p.Line({mid.x - c, mid.y - c}, {mid.x + c, mid.y + c}, std::max(1.0f, 1.6f * s), xc);
        p.Line({mid.x - c, mid.y + c}, {mid.x + c, mid.y - c}, std::max(1.0f, 1.6f * s), xc);
    }
    p.Fill({box.x, title.Bottom(), box.w, line}, theme::Sk().borderSoft);

    // --- Left: the skins, then what you can do with them.
    const float pad = std::round(14 * s);
    const float leftW = std::clamp(std::round(box.w * 0.24f), std::round(170 * s), std::round(230 * s));
    const ui::Rect left{box.x + pad, title.Bottom() + pad, leftW, box.Bottom() - title.Bottom() - 2 * pad};
    const float actH = std::round(30 * s), actGap = std::round(6 * s);
    const float actionsH = 3 * actH + 2 * actGap;
    const ui::Rect listR{left.x, left.y + std::round(22 * s), left.w, left.h - actionsH - std::round(22 * s) - pad};
    smallBold_->Draw(list_, {left.x, left.y}, "SKINS", theme::Sk().textFaint);
    const float rowH = std::round(34 * s);
    const auto& all = skins_.All();
    const float contentH = rowH * static_cast<float>(all.size());
    ed.skinScroll = std::clamp(ed.skinScroll, 0.0f, std::max(0.0f, contentH - listR.h));
    SetClip(listR);
    Interact(ui::MakeWidgetId(kWSkinScroll, 1), listR, [this, contentH, listR](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) {
            skinEditor_.skinScroll = std::clamp(skinEditor_.skinScroll - e.wheel * 40 * scale_, 0.0f, std::max(0.0f, contentH - listR.h));
            DamageAll();
        }
    });
    for (std::size_t i = 0; i < all.size(); ++i) {
        const SkinLibrary::Entry& entry = all[i];
        const ui::Rect row{listR.x, listR.y + static_cast<float>(i) * rowH - ed.skinScroll, listR.w, rowH - std::round(2 * s)};
        if (row.Bottom() < listR.y || row.y > listR.Bottom()) continue;
        const ui::WidgetId id = ui::MakeWidgetId(kWSkinListRow, static_cast<std::uint32_t>(i));
        const std::string name = entry.skin.name;
        Interact(id, row, [this, name](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Wheel) return;
            if (e.kind == ui::PointerEventKind::Click && name != skinEditor_.model.Original().name) SkinEditorSwitch(name);
        });
        const bool current = name == m.Original().name;
        const ui::ControlState cs = pointer_.StateOf(id);
        if (current) {
            p.FillRound(row, 6 * s, theme::Sk().rowSelected);
            p.FillRound({row.x, row.y + std::round(6 * s), std::round(2 * s), row.h - std::round(12 * s)}, s, theme::Sk().accent);
        } else if (cs != ui::ControlState::Normal) {
            p.FillRound(row, 6 * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
        }
        // A preview strip of the skin's own colours.
        const float sw = std::round(7 * s), sh = std::round(16 * s);
        float sx = row.x + std::round(10 * s);
        const float sy = std::round(row.y + (row.h - sh) * 0.5f);
        for (const ui::Color c : {entry.skin.panelBody, entry.skin.toolbar, entry.skin.accent, entry.skin.channelColors[1]}) {
            p.Fill({sx, sy, sw, sh}, c);
            sx += sw;
        }
        p.StrokeRound({row.x + std::round(10 * s), sy, 4 * sw, sh}, 0, line, theme::Sk().borderSoft);
        const float nx = sx + std::round(10 * s);
        const std::string hint = entry.premade ? "premade" : (entry.problems.empty() ? "" : "problems");
        const float hintW = hint.empty() ? 0.0f : small_->Measure(hint) + std::round(8 * s);
        regular_->Draw(list_, {nx, CentredY(row, *regular_)}, FitText(*regular_, name, row.Right() - nx - hintW - 8 * s),
                       current ? theme::Sk().text : theme::Sk().textDim);
        if (!hint.empty()) {
            small_->Draw(list_, {row.Right() - hintW, CentredY(row, *small_)}, hint, entry.problems.empty() ? theme::Sk().textFaint : theme::Sk().warning);
        }
    }
    ClearClip();
    const bool userSkin = !m.EditingPremade() && skins_.Find(m.Original().name) != nullptr && !skins_.Find(m.Original().name)->premade;
    const float aw = std::round((left.w - actGap) * 0.5f);
    const float ay = left.Bottom() - actionsH;
    button(10, {left.x, ay, aw, actH}, "Duplicate", true, false, [this] { SkinEditorSaveAs(); });
    button(11, {left.x + aw + actGap, ay, left.w - aw - actGap, actH}, "Rename", userSkin, false, [this] { SkinEditorRename(); });
    button(12, {left.x, ay + actH + actGap, aw, actH}, ed.confirm.rfind("delete:", 0) == 0 ? "Really?" : "Delete", userSkin, false,
           [this] { SkinEditorDelete(); });
    button(13, {left.x + aw + actGap, ay + actH + actGap, left.w - aw - actGap, actH}, "Import", true, false, [this] { SkinEditorImport(); });
    button(14, {left.x, ay + 2 * (actH + actGap), left.w, actH}, "Export (with images)", true, false, [this] { SkinEditorExport(); });

    // --- Right: tabs and the selected tab.
    const ui::Rect right{left.Right() + pad, title.Bottom() + pad, box.Right() - left.Right() - 2 * pad, box.Bottom() - title.Bottom() - 2 * pad};
    p.FillRound(right, 8 * s, theme::Sk().panelBody);
    const auto issues = m.Issues();
    const float tabH = std::round(36 * s);
    float tabX = right.x + std::round(6 * s);
    for (SkinEditorTab t : {SkinEditorTab::Colors, SkinEditorTab::Sizes, SkinEditorTab::Images, SkinEditorTab::Check}) {
        std::string label = TabName(t);
        if (t == SkinEditorTab::Check && !issues.empty()) label += "  " + std::to_string(issues.size());
        const float w = smallBold_->Measure(label) + std::round(28 * s);
        const ui::Rect tr{tabX, right.y + std::round(4 * s), w, tabH - std::round(8 * s)};
        const ui::WidgetId id = ui::MakeWidgetId(kWSkinTab, static_cast<std::uint32_t>(t));
        Interact(id, tr, [this, t](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) {
                skinEditor_.tab = t;
                skinEditor_.listScroll = 0;
                DamageAll();
            }
        });
        const bool on = ed.tab == t;
        const ui::ControlState cs = pointer_.StateOf(id);
        if (on) p.FillRound(tr, 6 * s, theme::Sk().rowSelected);
        else if (cs != ui::ControlState::Normal) p.FillRound(tr, 6 * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().rowHover);
        const ui::Color fg = t == SkinEditorTab::Check && !issues.empty() ? theme::Sk().warning : (on ? theme::Sk().text : theme::Sk().textDim);
        smallBold_->Draw(list_, {tr.x + std::round(14 * s), CentredY(tr, *smallBold_)}, label, fg);
        if (on) p.Fill({tr.x + std::round(10 * s), tr.Bottom() - std::round(2 * s), tr.w - std::round(20 * s), std::round(2 * s)}, theme::Sk().accent);
        tabX += w + std::round(4 * s);
    }
    const ui::Rect content{right.x + std::round(10 * s), right.y + tabH + std::round(6 * s), right.w - std::round(20 * s),
                           right.h - tabH - std::round(16 * s)};

    // A scrolling list of rows on the left of `area`, with its own wheel handler.
    auto scrollList = [&](const ui::Rect& area, float rowsH) {
        ed.listScroll = std::clamp(ed.listScroll, 0.0f, std::max(0.0f, rowsH - area.h));
        Interact(ui::MakeWidgetId(kWSkinScroll, 2), area, [this, rowsH, area](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Wheel) {
                skinEditor_.listScroll = std::clamp(skinEditor_.listScroll - e.wheel * 40 * scale_, 0.0f, std::max(0.0f, rowsH - area.h));
                DamageAll();
            }
        });
        if (rowsH > area.h) {
            const float thumbH = std::max(std::round(24 * s), area.h * area.h / rowsH);
            const float thumbY = area.y + (area.h - thumbH) * (ed.listScroll / (rowsH - area.h));
            p.FillRound({area.Right() - std::round(4 * s), thumbY, std::round(3 * s), thumbH}, 2 * s, theme::Sk().scrollThumb);
        }
    };

    if (ed.tab == SkinEditorTab::Colors) {
        const float pickerW = std::clamp(std::round(content.w * 0.36f), std::round(190 * s), std::round(280 * s));
        const ui::Rect listA{content.x, content.y, content.w - pickerW - pad, content.h};
        const ui::Rect pickA{listA.Right() + pad, content.y, pickerW, content.h};
        const float rh = std::round(30 * s);
        const int count = m.ColorCount();
        scrollList(listA, rh * static_cast<float>(count));
        SetClip(listA);
        for (int i = 0; i < count; ++i) {
            const ui::Rect row{listA.x, listA.y + static_cast<float>(i) * rh - ed.listScroll, listA.w - std::round(8 * s), rh - std::round(2 * s)};
            if (row.Bottom() < listA.y || row.y > listA.Bottom()) continue;
            const ui::WidgetId id = ui::MakeWidgetId(kWSkinRow, static_cast<std::uint32_t>(i));
            Interact(id, row, [this, i](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) {
                    skinEditor_.color = i;
                    DamageAll();
                }
            });
            const bool sel = i == ed.color;
            const ui::ControlState cs = pointer_.StateOf(id);
            if (sel) p.FillRound(row, 5 * s, theme::Sk().rowSelected);
            else if (cs != ui::ControlState::Normal) p.FillRound(row, 5 * s, theme::Sk().rowHover);
            const ui::Color c = m.GetColor(i);
            const float sw = rh - std::round(12 * s);
            const ui::Rect swR{row.x + std::round(8 * s), std::round(row.y + (row.h - sw) * 0.5f), sw * 1.6f, sw};
            p.FillRound(swR, 3 * s, {c.r, c.g, c.b, 255});
            if (c.a < 255) p.FillRound({swR.x + swR.w * 0.5f, swR.y, swR.w * 0.5f, swR.h}, 3 * s, c); // translucent half
            p.StrokeRound(swR, 3 * s, line, theme::Sk().borderSoft);
            const float nx = swR.Right() + std::round(10 * s);
            const std::string desc = m.ColorDescription(i);
            const float nameW = regular_->Measure(desc);
            regular_->Draw(list_, {nx, CentredY(row, *regular_)}, FitText(*regular_, desc, row.Right() - nx - 8 * s), sel ? theme::Sk().text : theme::Sk().textDim);
            const std::string key = m.ColorName(i);
            const float kx = nx + nameW + std::round(10 * s);
            if (kx + small_->Measure(key) < row.Right() - 8 * s) small_->Draw(list_, {kx, CentredY(row, *small_)}, key, theme::Sk().textFaint);
        }
        ClearClip();
        if (ed.color >= 0 && ed.color < count) {
            const int idx = ed.color;
            smallBold_->Draw(list_, {pickA.x, pickA.y}, FitText(*smallBold_, m.ColorDescription(idx), pickA.w), theme::Sk().text);
            const ui::Rect pr{pickA.x, pickA.y + std::round(24 * s), pickA.w, pickA.h - std::round(24 * s)};
            DrawSkinColorPicker(p, pr, m.GetColor(idx), [this, idx](ui::Color c) {
                skinEditor_.model.SetColor(idx, c);
                SkinEditorApply();
            }, [this, idx] { return skinEditor_.model.DefaultColor(idx); });
            // Any contrast problem this colour is part of.
            const std::string name = m.ColorName(idx);
            float wy = pr.Bottom() - std::round(18 * s);
            for (const ContrastIssue& is : issues) {
                if (is.foreground != name && is.background != name) continue;
                const std::string w = is.foreground + " on " + is.background + ": " + Fixed(static_cast<float>(is.ratio), 1) + ":1 (needs " + Fixed(static_cast<float>(is.minimum), 1) + ")";
                small_->Draw(list_, {pickA.x, wy}, FitText(*small_, w, pickA.w), theme::Sk().warning);
                wy -= small_->LineHeight();
                if (wy < pr.y + pr.h * 0.6f) break;
            }
        }
    } else if (ed.tab == SkinEditorTab::Sizes) {
        const auto& fields = SkinSizeFields();
        const float rh = std::round(40 * s);
        const int rows = static_cast<int>(fields.size()) + 3; // + corner scale, two fonts
        scrollList(content, rh * static_cast<float>(rows));
        SetClip(content);
        const float labelW = std::round(content.w * 0.42f);
        const float valueW = std::round(64 * s);
        for (int i = 0; i < rows; ++i) {
            const ui::Rect row{content.x, content.y + static_cast<float>(i) * rh - ed.listScroll, content.w - std::round(10 * s), rh - std::round(2 * s)};
            if (row.Bottom() < content.y || row.y > content.Bottom()) continue;
            if (i % 2 == 1) p.FillRound(row, 5 * s, theme::Sk().rowAlt);
            const ui::Rect ctrl{row.x + labelW, row.y + std::round(6 * s), row.w - labelW - valueW - std::round(16 * s), row.h - std::round(12 * s)};
            const ui::Rect valueR{ctrl.Right() + std::round(8 * s), row.y, valueW, row.h};
            std::string label, value;
            if (i < static_cast<int>(fields.size())) {
                const SkinSizeField& f = fields[static_cast<std::size_t>(i)];
                label = f.description;
                const float v = m.GetSize(i);
                value = Fixed(v, std::fabs(v - std::round(v)) < 0.01f ? 0 : 1) + " px";
                slider(static_cast<std::uint32_t>(i), ctrl, v, f.min, f.max, f.defaultValue, false, [this, i](float nv) {
                    skinEditor_.model.SetSize(i, std::round(nv * 2.0f) * 0.5f);
                    SkinEditorApply();
                });
            } else if (i == static_cast<int>(fields.size())) {
                label = "Corner roundness";
                value = Fixed(m.Working().radiusScale * 100.0f, 0) + "%";
                slider(500, ctrl, m.Working().radiusScale, kMinRadiusScale, kMaxRadiusScale, 1.0f, false, [this](float nv) {
                    skinEditor_.model.SetRadiusScale(std::round(nv * 20.0f) / 20.0f);
                    SkinEditorApply();
                });
            } else {
                const bool bold = i == static_cast<int>(fields.size()) + 2;
                label = bold ? "Bold font" : "Regular font";
                const std::string font = bold ? m.Working().fontBold : m.Working().fontRegular;
                button(static_cast<std::uint32_t>(600 + i), {ctrl.x, row.y + std::round(5 * s), ctrl.w + valueW + std::round(8 * s), row.h - std::round(10 * s)},
                       font, true, false, [this, bold] { SkinEditorChooseFont(bold); });
            }
            regular_->Draw(list_, {row.x + std::round(10 * s), CentredY(row, *regular_)}, FitText(*regular_, label, labelW - 16 * s), theme::Sk().text);
            if (!value.empty()) small_->Draw(list_, {valueR.Right() - small_->Measure(value), CentredY(valueR, *small_)}, value, theme::Sk().textDim);
        }
        ClearClip();
        small_->Draw(list_, {content.x, content.Bottom() - small_->LineHeight()}, "Double-click a slider to reset it", theme::Sk().textFaint);
    } else if (ed.tab == SkinEditorTab::Images) {
        const float pickerW = std::clamp(std::round(content.w * 0.36f), std::round(190 * s), std::round(280 * s));
        const ui::Rect listA{content.x, content.y, content.w - pickerW - pad, content.h};
        const ui::Rect pickA{listA.Right() + pad, content.y, pickerW, content.h};
        const float rh = std::round(118 * s);
        scrollList(listA, rh * static_cast<float>(kSkinImageSlots.size()));
        SetClip(listA);
        for (std::size_t i = 0; i < kSkinImageSlots.size(); ++i) {
            const std::string slot = kSkinImageSlots[i];
            const ui::Rect row{listA.x, listA.y + static_cast<float>(i) * rh - ed.listScroll, listA.w - std::round(10 * s), rh - std::round(6 * s)};
            if (row.Bottom() < listA.y || row.y > listA.Bottom()) continue;
            const bool sel = static_cast<int>(i) == ed.imageSlot;
            const ui::WidgetId id = ui::MakeWidgetId(kWSkinRow, 1000 + static_cast<std::uint32_t>(i));
            Interact(id, row, [this, i](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) {
                    skinEditor_.imageSlot = static_cast<int>(i);
                    DamageAll();
                }
            });
            const ui::ControlState slotState = pointer_.StateOf(id);
            p.FillRound(row, 6 * s, sel ? theme::Sk().rowSelected
                                        : (slotState == ui::ControlState::Pressed ? theme::Sk().wellPressed
                                                                                  : (slotState == ui::ControlState::Hover ? theme::Sk().rowHover : theme::Sk().rowAlt)));
            if (sel) p.FillRound({row.x, row.y + std::round(8 * s), std::round(2 * s), row.h - std::round(16 * s)}, s, theme::Sk().accent);
            const PanelImage* img = m.Image(slot);
            const float ix = row.x + std::round(12 * s);
            smallBold_->Draw(list_, {ix, row.y + std::round(10 * s)}, SlotTitle(slot), theme::Sk().text);
            const ui::Rect srcR{row.Right() - std::round(160 * s) - std::round(10 * s), row.y + std::round(6 * s), std::round(160 * s), std::round(26 * s)};
            button(static_cast<std::uint32_t>(700 + i), srcR, img != nullptr ? SourceTitle(img->source) : "None", true, false,
                   [this, slot] { SkinEditorChooseSource(slot); });
            if (img == nullptr) {
                small_->Draw(list_, {ix, row.y + std::round(40 * s)}, "No background picture", theme::Sk().textFaint);
                continue;
            }
            const PanelImage cur = *img;
            const float sy0 = row.y + std::round(40 * s), sh = std::round(22 * s), lw = std::round(62 * s);
            struct S {
                const char* label;
                float value, lo, hi, def;
                bool defer;
                int which;
            };
            const S sliders[] = {{"Opacity", cur.opacity, 0.0f, 1.0f, 0.15f, false, 0}, {"Blur", cur.blur, 0.0f, 32.0f, 0.0f, true, 1},
                                 {"Scale", cur.scale, 0.25f, 4.0f, 1.0f, false, 2}};
            for (int k = 0; k < 3; ++k) {
                const S& sl = sliders[k];
                const float y = sy0 + static_cast<float>(k) * sh;
                small_->Draw(list_, {ix, y + std::round((sh - small_->LineHeight()) * 0.5f)}, sl.label, theme::Sk().textDim);
                const std::string v = sl.which == 0 ? Fixed(sl.value * 100.0f, 0) + "%" : (sl.which == 1 ? Fixed(sl.value, 0) + " px" : Fixed(sl.value, 2) + "x");
                const float vw = std::round(48 * s);
                small_->Draw(list_, {row.Right() - std::round(10 * s) - small_->Measure(v), y + std::round((sh - small_->LineHeight()) * 0.5f)}, v, theme::Sk().textDim);
                slider(static_cast<std::uint32_t>(800 + i * 4 + static_cast<std::size_t>(k)), {ix + lw, y, row.Right() - ix - lw - vw - std::round(18 * s), sh},
                       sl.value, sl.lo, sl.hi, sl.def, sl.defer, [this, slot, which = sl.which](float nv) {
                           const PanelImage* now = skinEditor_.model.Image(slot);
                           if (now == nullptr) return;
                           PanelImage edit = *now;
                           if (which == 0) edit.opacity = std::round(nv * 100.0f) / 100.0f;
                           else if (which == 1) edit.blur = std::round(nv);
                           else edit.scale = std::round(nv * 20.0f) / 20.0f;
                           skinEditor_.model.SetImage(slot, edit);
                           SkinEditorApply();
                       });
            }
        }
        ClearClip();
        // The selected slot's tint.
        const std::string slot = kSkinImageSlots[static_cast<std::size_t>(std::clamp(ed.imageSlot, 0, static_cast<int>(kSkinImageSlots.size()) - 1))];
        if (const PanelImage* img = m.Image(slot)) {
            smallBold_->Draw(list_, {pickA.x, pickA.y}, FitText(*smallBold_, std::string("Tint: ") + SlotTitle(slot), pickA.w), theme::Sk().text);
            DrawSkinColorPicker(p, {pickA.x, pickA.y + std::round(24 * s), pickA.w, pickA.h - std::round(80 * s)}, img->tint,
                                [this, slot](ui::Color c) {
                                    const PanelImage* now = skinEditor_.model.Image(slot);
                                    if (now == nullptr) return;
                                    PanelImage edit = *now;
                                    edit.tint = c;
                                    skinEditor_.model.SetImage(slot, edit);
                                    SkinEditorApply();
                                }, [] { return kPickWhite; });
        } else {
            small_->Draw(list_, {pickA.x, pickA.y}, FitText(*small_, "Choose a picture or texture to tint it", pickA.w), theme::Sk().textFaint);
        }
        small_->Draw(list_, {pickA.x, content.Bottom() - 2 * small_->LineHeight()}, FitText(*small_, "Pictures: PNG or JPG. Textures tile;", pickA.w), theme::Sk().textFaint);
        small_->Draw(list_, {pickA.x, content.Bottom() - small_->LineHeight()}, FitText(*small_, "pictures cover the panel.", pickA.w), theme::Sk().textFaint);
    } else {
        // Check: every contrast problem; click one to fix its colour.
        if (issues.empty()) {
            const char* ok = "Every text and control colour passes the contrast check.";
            regular_->Draw(list_, {content.x + std::round(8 * s), content.y + std::round(12 * s)}, FitText(*regular_, ok, content.w), theme::Sk().good);
        } else {
            const float rh = std::round(34 * s);
            scrollList(content, rh * static_cast<float>(issues.size()));
            SetClip(content);
            for (std::size_t i = 0; i < issues.size(); ++i) {
                const ContrastIssue& is = issues[i];
                const ui::Rect row{content.x, content.y + static_cast<float>(i) * rh - ed.listScroll, content.w - std::round(10 * s), rh - std::round(2 * s)};
                if (row.Bottom() < content.y || row.y > content.Bottom()) continue;
                const ui::WidgetId id = ui::MakeWidgetId(kWSkinRow, 2000 + static_cast<std::uint32_t>(i));
                const std::string fg = is.foreground;
                Interact(id, row, [this, fg](const ui::PointerEvent& e) {
                    if (e.kind != ui::PointerEventKind::Click) return;
                    const int idx = skinEditor_.model.ColorIndexOf(fg);
                    if (idx >= 0) {
                        skinEditor_.color = idx;
                        skinEditor_.tab = SkinEditorTab::Colors;
                        // Scroll the colour list so it shows.
                        skinEditor_.listScroll = std::max(0.0f, static_cast<float>(idx) * std::round(30 * scale_) - std::round(60 * scale_));
                    }
                    DamageAll();
                });
                const ui::ControlState cs = pointer_.StateOf(id);
                p.FillRound(row, 5 * s, cs == ui::ControlState::Normal ? theme::Sk().rowAlt : theme::Sk().rowHover);
                const std::string text = is.foreground + " on " + is.background;
                regular_->Draw(list_, {row.x + std::round(12 * s), CentredY(row, *regular_)}, FitText(*regular_, text, row.w * 0.6f), theme::Sk().text);
                const std::string ratio = Fixed(static_cast<float>(is.ratio), 2) + ":1   needs " + Fixed(static_cast<float>(is.minimum), 1) + ":1";
                small_->Draw(list_, {row.Right() - small_->Measure(ratio) - std::round(12 * s), CentredY(row, *small_)}, ratio, theme::Sk().warning);
            }
            ClearClip();
        }
    }
}

} // namespace rgsdaw::app
