#include "Theme.h"

namespace rgsdaw::app::theme {

namespace {
Skin& Active() {
    static Skin skin = DefaultSkin();
    return skin;
}
} // namespace

const Skin& Sk() { return Active(); }
void SetActive(const Skin& skin) { Active() = skin; }

} // namespace rgsdaw::app::theme
