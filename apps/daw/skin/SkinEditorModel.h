#pragma once
// What the skin editor edits, with no drawing: a working copy of a skin,
// colour editing in HSV, sizes kept inside their limits, contrast warnings,
// save naming, and portable skin packages (import/export with images).

#include "Skin.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace rgsdaw::app {

struct Hsv {
    float h = 0; // degrees, 0..360
    float s = 0; // 0..1
    float v = 0; // 0..1
};
Hsv ToHsv(ui::Color c);
ui::Color FromHsv(Hsv hsv, std::uint8_t alpha);

enum class SkinEditorTab { Colors, Sizes, Images, Check };

// "Default" -> "Default copy", "Default copy 2", ... (not already in `lib`).
std::string UniqueSkinName(const SkinLibrary& lib, const std::string& base);

class SkinEditorModel {
public:
    // Starts editing `skin` (a copy). `premade` skins are saved as a copy.
    void Begin(const Skin& skin, bool premade);
    const Skin& Working() const noexcept { return working_; }
    const Skin& Original() const noexcept { return original_; }
    bool Dirty() const { return !(working_ == original_); }
    bool EditingPremade() const noexcept { return premade_; }
    void Revert() { working_ = original_; }

    // Colours, in list order: the 8 channel colours, then every skin colour.
    int ColorCount() const;
    std::string ColorName(int index) const;
    std::string ColorDescription(int index) const;
    ui::Color GetColor(int index) const;
    void SetColor(int index, ui::Color c);
    ui::Color DefaultColor(int index) const;   // the Default skin's value
    int ColorIndexOf(const std::string& name) const; // -1 if none; accepts "channels[3]"

    // Sizes (SkinSizeFields order), clamped to their limits.
    void SetSize(int index, float value);
    float GetSize(int index) const;
    void SetRadiusScale(float value);

    // Panel images by slot name (kSkinImageSlots). An empty source removes it.
    void SetImage(const std::string& slot, const PanelImage& image);
    const PanelImage* Image(const std::string& slot) const;

    void SetFonts(const std::string& regular, const std::string& bold);

    std::vector<ContrastIssue> Issues() const { return CheckContrast(working_); }

    // The name Save would use: the skin's own name, or a new unique one for a
    // premade skin.
    std::string SaveName(const SkinLibrary& lib) const;
    // After saving as `name`: that is now the original, not premade.
    void MarkSaved(const std::string& name);

private:
    Skin working_, original_;
    bool premade_ = false;
};

// A single portable file: the skin JSON with every image file it uses
// embedded (base64), so it can be shared. Textures need no embedding.
bool ExportSkinPackage(const Skin& skin, const std::filesystem::path& skinFolder, const std::filesystem::path& out,
                       std::string& error);
// Reads a package (or a plain skin .json), writes its images into
// `skinFolder`/images/<skin-file-stem>/, and returns the skin with image
// sources pointing there. Problems are listed; nothing throws.
std::optional<Skin> ImportSkinPackage(const std::filesystem::path& file, const std::filesystem::path& skinFolder,
                                      std::vector<std::string>& problems);

std::string Base64Encode(const std::vector<std::uint8_t>& bytes);
std::optional<std::vector<std::uint8_t>> Base64Decode(const std::string& text);

} // namespace rgsdaw::app
