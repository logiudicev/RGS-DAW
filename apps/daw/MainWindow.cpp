// The main window: toolbar, browser, the panel stack and the status bar.
// The panels themselves are drawn in ChannelRack.cpp, Playlist.cpp,
// PianoRoll.cpp and Mixer.cpp.

#include "DawApp.h"
#include "DrawUtil.h"
#include "Theme.h"
#include "WidgetIds.h"

#include "rgsdaw/model/Edits.h"
#include "rgsdaw/model/ProjectFile.h"
#include "rgsdaw/model/Timing.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <ctime>

namespace rgsdaw::app {

namespace {
#if RGSDAW_HAVE_PLUGINS
// Tooltip addition for plugins that run through the Windows bridge.
std::string WindowsNote(const rgsdaw::plugins::PluginInfo& p) {
    return rgsdaw::plugins::NeedsBridge(p.path) ? "  (Windows plugin, runs through Wine)" : "";
}
#endif
} // namespace

namespace {

std::size_t PanelIndex(model::View v) {
    switch (v) {
    case model::View::ChannelRack: return static_cast<std::size_t>(PanelId::ChannelRack);
    case model::View::PianoRoll: return static_cast<std::size_t>(PanelId::PianoRoll);
    case model::View::Playlist: return static_cast<std::size_t>(PanelId::Playlist);
    case model::View::Mixer: return static_cast<std::size_t>(PanelId::Mixer);
    case model::View::Browser: break;
    }
    return 0;
}

model::View ViewOf(PanelId id) {
    switch (id) {
    case PanelId::ChannelRack: return model::View::ChannelRack;
    case PanelId::PianoRoll: return model::View::PianoRoll;
    case PanelId::Playlist: return model::View::Playlist;
    case PanelId::Mixer: return model::View::Mixer;
    }
    return model::View::Playlist;
}

const char* PanelTitle(PanelId id) {
    switch (id) {
    case PanelId::ChannelRack: return "Channel Rack";
    case PanelId::PianoRoll: return "Piano Roll";
    case PanelId::Playlist: return "Playlist";
    case PanelId::Mixer: return "Mixer";
    }
    return "";
}

const char* ViewKey(model::View v) {
    switch (v) {
    case model::View::Browser: return "Alt+F8";
    case model::View::ChannelRack: return "F6";
    case model::View::PianoRoll: return "F7";
    case model::View::Playlist: return "F5";
    case model::View::Mixer: return "F9";
    }
    return "";
}

} // namespace

// --- Layout and view state -------------------------------------------------------

const MainLayout& DawApp::CurrentLayout() {
    layoutInput_.width = static_cast<float>(pixelWidth_);
    layoutInput_.height = static_cast<float>(pixelHeight_);
    layoutInput_.scale = scale_;
    layoutInput_.channels = undo_.Document().tracks.size() + 1; // + the add-channel row
    layout_ = ComputeMainLayout(layoutInput_);
    return layout_;
}

void DawApp::ToggleView(model::View view) {
    if (view == model::View::Browser) {
        layoutInput_.browser = !layoutInput_.browser;
    } else {
        auto& open = layoutInput_.panels[PanelIndex(view)];
        open = !open;
    }
    DamageAll();
}

void DawApp::ToggleSongMode() {
    songMode_ = !songMode_;
    pluginNote_ = songMode_ ? "Song mode: the Playlist plays" : "Pattern mode: the selected pattern loops";
    if (engine_.IsPlaying()) engine_.Seek(songMode_ ? BeatFrame(songPositionBeat_) : 0);
    SyncWithDocument(); // new schedule for the mode
    DamageAll();
}

double DawApp::PlayheadBeats() const {
    // Stopped in song mode, the playhead is the song position (where Play starts).
    if (songMode_ && !engine_.IsPlaying()) return songPositionBeat_;
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    return model::FramesToBeats(engine_.PositionFrames(), undo_.Document().tempo, rate);
}

void DawApp::UpdateCpu(double now) {
    // Process CPU time over wall time, sampled at most once a second.
    const double proc = static_cast<double>(std::clock()) / CLOCKS_PER_SEC;
    if (cpuLastWall_ > 0.0 && now - cpuLastWall_ >= 1.0) {
        const double before = cpuPercent_;
        cpuPercent_ = std::clamp((proc - cpuLastProc_) / (now - cpuLastWall_) * 100.0, 0.0, 999.0);
        if (std::lround(before) != std::lround(cpuPercent_)) damage_.Add(CurrentLayout().tools.cpu);
    }
    if (cpuLastWall_ <= 0.0 || now - cpuLastWall_ >= 1.0) {
        cpuLastWall_ = now;
        cpuLastProc_ = proc;
    }
}

const std::vector<std::pair<float, float>>& DawApp::WaveformFor(const std::string& takeFile) {
    if (auto it = waveforms_.find(takeFile); it != waveforms_.end()) return it->second;
    // Computed once per take by the streamer's disk thread (up to 2048
    // min/max pairs; drawing picks the buckets under each pixel). Until then:
    // none, and the streamer wakes the UI when it's ready.
    static const std::vector<std::pair<float, float>> kNone;
    const auto stream = TakeStreamFor(takeFile);
    if (!stream || !stream->PeaksReady()) return kNone;
    return waveforms_[takeFile] = stream->Peaks();
}

// --- Frame ----------------------------------------------------------------------

void DawApp::DrawFrame() {
    const float s = scale_;
    const ui::Point white = text_.Atlas().WhiteUv();
    regular_->SetPixelSize(theme::Sk().fontSize * s);
    bold_->SetPixelSize(theme::Sk().titleFontSize * s);
    small_->SetPixelSize(theme::Sk().smallFontSize * s);
    smallBold_->SetPixelSize(theme::Sk().smallFontSize * s);
    time_->SetPixelSize(theme::Sk().timeFontSize * s);
    const float pad = std::round(theme::Sk().padding * s);

    list_.Clear();
    hits_.Clear();
    handlers_.clear();
    stepTargets_.clear();
    ui::Painter p(list_, sprites_, white);
    const MainLayout& l = CurrentLayout();
    p.Fill({0, 0, static_cast<float>(pixelWidth_), static_cast<float>(pixelHeight_)}, theme::Sk().gap);

    DrawToolbar(p, l);

    if (layoutInput_.browser) {
        DrawBrowser(p, l.browser);
        const ui::WidgetId sid = ui::MakeWidgetId(kWBrowserSplitter);
        Interact(sid, l.browserSplitter, [this](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) dragStartValue_ = layoutInput_.browserWidth;
            if (e.kind == ui::PointerEventKind::Drag) {
                layoutInput_.browserWidth = std::max(kMinBrowserWidth, dragStartValue_ + e.dx / scale_);
            }
        });
        if (pointer_.StateOf(sid) != ui::ControlState::Normal) p.Fill(l.browserSplitter, theme::Sk().splitterHover);
    }

    for (const PanelRect& panel : l.panels) {
        DrawPanelChrome(p, panel);
        SetClip(panel.body);
        switch (panel.id) {
        case PanelId::ChannelRack: DrawChannelRack(p, panel.body); break;
        case PanelId::PianoRoll: DrawPianoRoll(p, panel.body); break;
        case PanelId::Playlist: DrawPlaylist(p, panel.body); break;
        case PanelId::Mixer: DrawMixer(p, panel.body); break;
        }
        ClearClip();
    }
    for (const auto& [id, r] : l.splitters) {
        const PanelId above = id;
        const ui::WidgetId sid = ui::MakeWidgetId(kWPanelSplitter, static_cast<std::uint32_t>(above));
        const PanelRect* panel = l.Find(above);
        const float startH = panel ? panel->frame.h : 0.0f;
        // Dragging a splitter resizes the panel above it, unless that is the
        // Playlist (which flexes): then it resizes the panel below.
        PanelId target = above;
        float sign = 1.0f;
        if (above == PanelId::Playlist) {
            for (std::size_t i = 0; i + 1 < l.panels.size(); ++i) {
                if (l.panels[i].id == above) {
                    target = l.panels[i + 1].id;
                    sign = -1.0f;
                }
            }
        }
        const PanelRect* tp = l.Find(target);
        const float targetStart = tp ? tp->frame.h : startH;
        Interact(sid, r.Inset(-std::round(2 * s)), [this, target, sign, targetStart](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) dragStartValue_ = targetStart / scale_;
            if (e.kind == ui::PointerEventKind::Drag) {
                layoutInput_.panelHeights[static_cast<std::size_t>(target)] =
                    std::max(kPanelHeaderHeight + kMinPanelBody, dragStartValue_ + sign * e.dy / scale_);
            }
            if (e.kind == ui::PointerEventKind::DoubleClick && target == PanelId::ChannelRack) {
                layoutInput_.panelHeights[static_cast<std::size_t>(target)] = 0; // fit the channels
            }
        });
        if (pointer_.StateOf(sid) != ui::ControlState::Normal) p.Fill(r, theme::Sk().splitterHover);
    }
    if (l.panels.empty()) {
        p.Fill(l.workspace, theme::Sk().panelBody);
        const char* msg = "All panels are closed";
        const float mw = bold_->Measure(msg);
        bold_->Draw(list_, {std::round(l.workspace.x + (l.workspace.w - mw) * 0.5f), std::round(l.workspace.y + l.workspace.h * 0.4f)},
                    msg, theme::Sk().textDim);
        const std::string hint = "F5 Playlist   F6 Channel Rack   F7 Piano Roll   F9 Mixer";
        const float hw = small_->Measure(hint);
        small_->Draw(list_, {std::round(l.workspace.x + (l.workspace.w - hw) * 0.5f),
                             std::round(l.workspace.y + l.workspace.h * 0.4f + bold_->LineHeight() + 10 * s)},
                     hint, theme::Sk().textFaint);
    }

    DrawStatusBar(p, l.status);

    FlushTooltip(p);
    if (effectEditor_.open) {
        DrawEffectEditor(p);
        FlushTooltip(p);
    }
    if (skinEditor_.open) {
        DrawSkinEditor(p);
        FlushTooltip(p);
    }
    if (exportWin_.open) {
        DrawExportWindow(p);
        FlushTooltip(p);
    }
    if (picker_.IsOpen()) {
        DrawPicker(s, pad);
        FlushTooltip(p);
    }

    if (renderer_->Render(list_, text_.Atlas(), damage_.Rects(), pixelWidth_, pixelHeight_)) {
        ++framesDrawn_;
    }
    damage_.Clear();
}

// --- Toolbar --------------------------------------------------------------------

void DawApp::DrawPanelIcon(ui::Painter& p, model::View view, const ui::Rect& r, ui::Color c) {
    const float s = scale_;
    const float lw = std::max(1.0f, std::round(1.5f * s));
    const float x = r.x, y = r.y, w = r.w, h = r.h;
    switch (view) {
    case model::View::Browser: // a list
        for (int i = 0; i < 3; ++i) {
            const float yy = std::round(y + h * (0.28f + 0.22f * static_cast<float>(i)));
            p.Circle({x + w * 0.22f, yy}, 1.4f * s, c);
            p.Line({x + w * 0.36f, yy}, {x + w * 0.82f, yy}, lw, c);
        }
        break;
    case model::View::ChannelRack: // rows of steps
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 4; ++col) {
                const bool on = (row + col) % 3 == 0;
                const ui::Rect cell{std::round(x + w * (0.16f + 0.18f * static_cast<float>(col))),
                                    std::round(y + h * (0.22f + 0.2f * static_cast<float>(row))), std::round(w * 0.13f),
                                    std::round(h * 0.14f)};
                p.FillRound(cell, s, on ? c : theme::WithAlpha(c, 70));
            }
        }
        break;
    case model::View::PianoRoll: // notes on a grid
        p.FillRound({x + w * 0.16f, y + h * 0.26f, w * 0.3f, h * 0.12f}, s, c);
        p.FillRound({x + w * 0.4f, y + h * 0.46f, w * 0.26f, h * 0.12f}, s, c);
        p.FillRound({x + w * 0.58f, y + h * 0.66f, w * 0.28f, h * 0.12f}, s, c);
        break;
    case model::View::Playlist: // clips on lanes
        p.FillRound({x + w * 0.14f, y + h * 0.24f, w * 0.42f, h * 0.18f}, 1.5f * s, c);
        p.FillRound({x + w * 0.44f, y + h * 0.56f, w * 0.42f, h * 0.18f}, 1.5f * s, theme::WithAlpha(c, 160));
        break;
    case model::View::Mixer: // three faders
        for (int i = 0; i < 3; ++i) {
            const float fx = std::round(x + w * (0.28f + 0.22f * static_cast<float>(i)));
            p.Line({fx, y + h * 0.2f}, {fx, y + h * 0.8f}, lw, theme::WithAlpha(c, 120));
            const float cap = y + h * (i == 1 ? 0.35f : (i == 0 ? 0.55f : 0.65f));
            p.FillRound({fx - w * 0.08f, cap - h * 0.05f, w * 0.16f, h * 0.1f}, s, c);
        }
        break;
    }
}

void DawApp::DrawToolbar(ui::Painter& p, const MainLayout& l) {
    const float s = scale_;
    const float line = std::max(1.0f, std::round(s));
    const ToolbarLayout& t = l.tools;
    const model::Project& doc = undo_.Document();
    const ui::ControlStyle st = Style();
    p.Fill(l.toolbar, theme::Sk().toolbar);
    DrawPanelImage(p, "toolbar", l.toolbar, 0.0f);

    // Logo.
    p.FillRound(t.logo, 7 * s, theme::Sk().accent);
    const float rw = bold_->Measure("R");
    bold_->Draw(list_, {std::round(t.logo.x + (t.logo.w - rw) * 0.5f), CentredY(t.logo, *bold_)}, "R", theme::Sk().textOnColor);
    if (IsDirty()) p.Circle({t.logo.Right() - 1, t.logo.y + 1}, std::round(3.5f * s), theme::Sk().text); // unsaved

    // Pattern / song mode: a two-segment switch.
    {
        p.FillRound(t.mode, 8 * s, theme::Sk().well);
        const ui::WidgetId id = ui::MakeWidgetId(kWMode);
        Interact(id, t.mode, [this](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) RunControl("toolbar.mode_toggle");
        });
        const ui::ControlState cs = pointer_.StateOf(id);
        const float half = std::round(t.mode.w * 0.5f);
        const ui::Rect pat{t.mode.x + 3 * s, t.mode.y + 3 * s, half - 3 * s, t.mode.h - 6 * s};
        const ui::Rect song{t.mode.x + half, t.mode.y + 3 * s, t.mode.w - half - 3 * s, t.mode.h - 6 * s};
        const ui::Rect active = songMode_ ? song : pat;
        p.FillRound(active, 6 * s, cs == ui::ControlState::Pressed ? theme::Sk().facePressed
                                                                    : (cs == ui::ControlState::Hover ? theme::Sk().faceHover : theme::Sk().face));
        auto label = [&](const ui::Rect& r, const char* text, bool on) {
            const float w = smallBold_->Measure(text);
            smallBold_->Draw(list_, {std::round(r.x + (r.w - w) * 0.5f), CentredY(r, *smallBold_)}, text,
                             on ? theme::Sk().text : theme::Sk().textFaint);
        };
        label(pat, "PAT", !songMode_);
        label(song, "SONG", songMode_);
        if (cs == ui::ControlState::Hover) DrawTooltip(p, t.mode, "Pattern or song mode (L)");
    }

    // Transport: stop, play, record, then the clock and the tempo.
    {
        const bool playing = engine_.IsPlaying();
        const bool recordingNow = engine_.IsRecording();
        p.FillRound(t.transport, 10 * s, theme::Sk().well);
        const float inset = std::round(4 * s);
        const float bw = std::round(34 * s);
        const float bh = t.transport.h - 2 * inset;
        const float icon = std::round(16 * s);
        float bx = t.transport.x + inset;
        auto button = [&](std::uint32_t kind, ui::Icon ic, bool active, ui::Color activeColor, ui::Color idleColor,
                          std::function<void()> action, const char* tip) {
            const ui::Rect b{bx, t.transport.y + inset, bw, bh};
            const ui::WidgetId wid = ui::MakeWidgetId(kind);
            Interact(wid, b, [action](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) action();
            });
            const ui::ControlState cs = pointer_.StateOf(wid);
            if (active) {
                p.FillRound(b, 7 * s, theme::WithAlpha(activeColor, cs == ui::ControlState::Pressed ? 70 : 44));
            } else if (cs != ui::ControlState::Normal) {
                p.FillRound(b, 7 * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
            }
            const float off = cs == ui::ControlState::Pressed ? std::round(s) : 0.0f;
            p.DrawIcon(ic, {std::round(b.x + (b.w - icon) * 0.5f), std::round(b.y + (b.h - icon) * 0.5f + off), icon, icon},
                       active ? activeColor : (cs == ui::ControlState::Hover ? theme::Sk().text : idleColor));
            if (cs == ui::ControlState::Hover) DrawTooltip(p, b, tip);
            bx += bw;
        };
        button(kWStop, ui::Icon::Stop, !playing, theme::Sk().text, theme::Sk().textDim,
               [this] { if (engine_.IsPlaying()) RunControl("transport.play_button"); }, "Stop (Space)");
        button(kWPlay, ui::Icon::Play, playing && !recordingNow, theme::Sk().good, theme::Sk().textDim,
               [this] { if (!engine_.IsPlaying()) RunControl("transport.play_button"); }, "Play (Space)");
        button(kWRecord, ui::Icon::Record, recordingNow, theme::Sk().danger,
               CanRecord() ? theme::WithAlpha(theme::Sk().danger, 220) : theme::Sk().textFaint,
               [this] { RunControl("transport.record_button"); }, "Record armed channels (Ctrl+R)");
        button(kWMetronome, ui::Icon::Metronome, settings_.metronome, theme::Sk().accent, theme::Sk().textDim,
               [this] { controller_.Commands().Run("transport.metronome"); }, settings_.metronome ? "Metronome on (Ctrl+M)" : "Metronome off (Ctrl+M)");

        // Clock.
        const double rate = device_ ? device_->SampleRate() : 48000.0;
        const std::uint64_t frames = engine_.PositionFrames();
        const double seconds = static_cast<double>(frames) / rate;
        std::string clock;
        if (clockShowsBars_) {
            clock = model::FormatBarsBeatsTicks(model::ToBarsBeatsTicks(model::FramesToBeats(frames, doc.tempo, rate), doc.timeSignature));
        } else {
            clock = model::FormatMinutesSeconds(seconds);
            clock.pop_back(); // centiseconds are enough on screen
        }
        const ui::WidgetId clockId = ui::MakeWidgetId(kWClock);
        Interact(clockId, t.clock, [this](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) clockShowsBars_ = !clockShowsBars_;
        });
        const ui::ControlState clockState = pointer_.StateOf(clockId);
        if (clockState != ui::ControlState::Normal) {
            p.FillRound(t.clock.Inset(std::round(4 * s)), 6 * s,
                        clockState == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
            DrawTooltip(p, t.clock, clockShowsBars_ ? "Bars:beats:ticks - click for min:sec" : "Min:sec - click for bars:beats:ticks");
        }
        const float cw = time_->Measure(clock);
        time_->Draw(list_, {std::round(t.clock.x + (t.clock.w - cw) * 0.5f), CentredY(t.clock, *time_)}, clock,
                    recordingNow ? theme::Sk().danger : (playing ? theme::Sk().text : theme::Sk().textDim));
        shownClockTenths_ = static_cast<std::uint64_t>(seconds * 30.0);

        // Tempo: drag up or down (Shift for 0.1 BPM), wheel nudges, double-click resets.
        const ui::WidgetId tempoId = ui::MakeWidgetId(kWTempo);
        Interact(tempoId, t.tempo, [this](const ui::PointerEvent& e) {
            switch (e.kind) {
            case ui::PointerEventKind::DragStart: dragStartValue_ = static_cast<float>(undo_.Document().tempo); break;
            case ui::PointerEventKind::Drag: {
                const double step = (e.mods & model::kModShift) ? 0.1 : 1.0;
                const double bpm = static_cast<double>(dragStartValue_) - static_cast<double>(e.dy) / (4.0 * static_cast<double>(scale_)) * step;
                controller_.SetTempo(std::round(bpm / step) * step);
                break;
            }
            case ui::PointerEventKind::Wheel: RunControl(e.wheel > 0 ? "song.tempo_wheel_up" : "song.tempo_wheel_down"); break;
            case ui::PointerEventKind::DoubleClick: controller_.Commands().Run("song.tempo_reset"); break;
            default: break;
            }
        });
        const ui::ControlState tempoState = pointer_.StateOf(tempoId);
        p.FillRound(t.tempo, 6 * s,
                    tempoState == ui::ControlState::Pressed ? theme::Sk().wellPressed
                                                            : (tempoState == ui::ControlState::Hover ? theme::Sk().cardHover : theme::Sk().panelBody));
        char bpm[32];
        if (std::fabs(doc.tempo - std::round(doc.tempo)) < 0.001) std::snprintf(bpm, sizeof(bpm), "%.0f", doc.tempo);
        else std::snprintf(bpm, sizeof(bpm), "%.1f", doc.tempo);
        const std::string sig = std::to_string(doc.timeSignature.beatsPerBar) + "/" + std::to_string(doc.timeSignature.beatUnit);
        const float bpmW = bold_->Measure(bpm);
        const float unitW = small_->Measure("BPM");
        const float tx = std::round(t.tempo.x + (t.tempo.w - (bpmW + 4 * s + unitW)) * 0.5f);
        const float rowY = std::round(t.tempo.y + (t.tempo.h - bold_->LineHeight() - small_->LineHeight() * 0.8f) * 0.5f);
        bold_->Draw(list_, {tx, rowY}, bpm, theme::Sk().text);
        small_->Draw(list_, {tx + bpmW + std::round(4 * s), rowY + std::round(2 * s)}, "BPM", theme::Sk().textDim);
        const float sw = small_->Measure(sig);
        small_->Draw(list_, {std::round(t.tempo.x + (t.tempo.w - sw) * 0.5f), rowY + bold_->LineHeight() - std::round(3 * s)},
                     sig, theme::Sk().textFaint);
        if (tempoState == ui::ControlState::Hover) DrawTooltip(p, t.tempo, "Tempo: drag, wheel or Alt+Up/Down; double-click for 120");
    }

    // Pattern selector: arrows, colour, name (click for the list), new.
    if (!t.pattern.Empty()) {
        const model::Pattern* pat = doc.FindPattern(controller_.SelectedPattern());
        p.FillRound(t.pattern, 8 * s, theme::Sk().well);
        const float arrowW = std::round(22 * s);
        const ui::Rect prev{t.pattern.x, t.pattern.y, arrowW, t.pattern.h};
        const ui::Rect next{t.pattern.Right() - arrowW * 2, t.pattern.y, arrowW, t.pattern.h};
        const ui::Rect add{t.pattern.Right() - arrowW, t.pattern.y, arrowW, t.pattern.h};
        const ui::Rect name{prev.Right(), t.pattern.y, next.x - prev.Right(), t.pattern.h};
        auto arrow = [&](std::uint32_t kind, const ui::Rect& r, std::string_view control, int dir, const char* tip) {
            const ui::WidgetId id = ui::MakeWidgetId(kind);
            Interact(id, r, [this, control](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) RunControl(control);
            });
            const ui::ControlState cs = pointer_.StateOf(id);
            if (cs != ui::ControlState::Normal) p.FillRound(r.Inset(3 * s), 5 * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
            const ui::Color c = cs == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text;
            const float cx = r.x + r.w * 0.5f;
            const float cy = r.y + r.h * 0.5f;
            const float a = 4 * s;
            const float lw = std::max(1.5f, 1.6f * s);
            if (dir == 0) { // plus
                p.Line({cx - a, cy}, {cx + a, cy}, lw, c);
                p.Line({cx, cy - a}, {cx, cy + a}, lw, c);
            } else {
                const float d = static_cast<float>(dir) * a * 0.6f;
                p.Line({cx - d, cy - a}, {cx + d, cy}, lw, c);
                p.Line({cx + d, cy}, {cx - d, cy + a}, lw, c);
            }
            if (cs == ui::ControlState::Hover) DrawTooltip(p, r, tip);
        };
        arrow(kWPatternPrev, prev, "toolbar.pattern_previous", -1, "Previous pattern (Page Up)");
        arrow(kWPatternNext, next, "toolbar.pattern_next", 1, "Next pattern (Page Down)");
        arrow(kWPatternNew, add, "toolbar.pattern_new", 0, "New pattern (F4)");
        const ui::WidgetId nid = ui::MakeWidgetId(kWPatternName);
        Interact(nid, name, [this](const ui::PointerEvent& e) {
            // Drag the current pattern onto the Playlist; click to choose one.
            if (e.kind == ui::PointerEventKind::DragStart) PlStartDrop(model::ClipKind::Pattern, controller_.SelectedPattern(), 0);
            if (e.kind == ui::PointerEventKind::Drag) PlDropMoved(e);
            if (e.kind == ui::PointerEventKind::DragEnd) PlFinishDrop();
            if (e.kind != ui::PointerEventKind::Click) return;
            std::vector<PickerItem> items;
            for (const model::Pattern& pp : undo_.Document().patterns) {
                const std::uint32_t pid = pp.id;
                items.push_back({pp.name, pp.id == controller_.SelectedPattern() ? "current" : "",
                                 [this, pid] { controller_.SelectPattern(pid); }});
            }
            items.push_back({"New pattern", "F4", [this] { RunControl("toolbar.pattern_new"); }});
            picker_.Open("Choose a pattern", std::move(items));
            SDL_StartTextInput(window_);
        });
        const ui::ControlState ns = pointer_.StateOf(nid);
        if (ns != ui::ControlState::Normal) p.FillRound(name.Inset(3 * s), 5 * s, ns == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
        if (pat != nullptr) {
            const ui::Color pc = theme::PaletteColor(pat->color);
            p.FillRound({name.x + 4 * s, std::round(name.y + (name.h - 14 * s) * 0.5f), std::round(4 * s), std::round(14 * s)}, 2 * s, pc);
            regular_->Draw(list_, {name.x + std::round(14 * s), CentredY(name, *regular_)},
                           FitText(*regular_, pat->name, name.w - 18 * s), theme::Sk().text);
        }
    }

    // Panel buttons, lit when the panel is open.
    {
        const model::View views[5] = {model::View::Browser, model::View::ChannelRack, model::View::PianoRoll,
                                      model::View::Playlist, model::View::Mixer};
        const char* controls[5] = {"toolbar.browser_button", "toolbar.channel_rack_button", "toolbar.piano_roll_button",
                                   "toolbar.playlist_button", "toolbar.mixer_button"};
        const char* names[5] = {"Browser", "Channel Rack", "Piano Roll", "Playlist", "Mixer"};
        for (std::size_t i = 0; i < 5; ++i) {
            const ui::Rect& r = t.panelButtons[i];
            if (r.Empty()) continue;
            const bool open = i == 0 ? layoutInput_.browser : layoutInput_.panels[PanelIndex(views[i])];
            const ui::WidgetId id = ui::MakeWidgetId(kWPanelButton, static_cast<std::uint32_t>(i));
            const std::string_view control = controls[i];
            Interact(id, r, [this, control](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click) RunControl(control);
            });
            const ui::ControlState cs = pointer_.StateOf(id);
            ui::Color back = open ? theme::Sk().face : theme::Sk().well;
            if (cs == ui::ControlState::Hover) back = open ? theme::Sk().faceHover : theme::Sk().cardHover;
            if (cs == ui::ControlState::Pressed) back = theme::Sk().wellPressed;
            p.FillRound(r, 6 * s, back);
            const float icon = std::min(r.w, r.h) - std::round(10 * s);
            DrawPanelIcon(p, views[i], {std::round(r.x + (r.w - icon) * 0.5f), std::round(r.y + (r.h - icon) * 0.5f), icon, icon},
                          open ? theme::Sk().text : theme::Sk().textFaint);
            if (cs == ui::ControlState::Hover) DrawTooltip(p, r, std::string(names[i]) + " (" + ViewKey(views[i]) + ")");
        }
    }

    // CPU.
    if (!t.cpu.Empty()) {
        char cpu[32];
        std::snprintf(cpu, sizeof(cpu), "%.0f%%", cpuPercent_);
        smallBold_->Draw(list_, {t.cpu.x, std::round(t.cpu.y + 4 * s)}, "CPU", theme::Sk().textFaint);
        small_->Draw(list_, {t.cpu.x + smallBold_->Measure("CPU") + std::round(6 * s), std::round(t.cpu.y + 4 * s)}, cpu,
                     theme::Sk().textDim);
        const ui::Rect bar{t.cpu.x, std::round(t.cpu.Bottom() - 12 * s), t.cpu.w, std::round(4 * s)};
        p.FillRound(bar, 2 * s, theme::Sk().well);
        const float frac = static_cast<float>(std::clamp(cpuPercent_ / 100.0, 0.0, 1.0));
        p.FillRound({bar.x, bar.y, std::max(bar.h, bar.w * frac), bar.h}, 2 * s,
                    cpuPercent_ > 80 ? theme::Sk().danger : (cpuPercent_ > 50 ? theme::Sk().warning : theme::Sk().good));
    }

    // Master loudness: short-term big, integrated and true peak under it.
    if (!t.loudness.Empty() && loudness_) {
        const ui::WidgetId lid = ui::MakeWidgetId(kWLoudness);
        Interact(lid, t.loudness, [this](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) ResetLoudness();
        });
        auto fmt = [](std::optional<double> v) {
            if (!v || *v < -70.0) return std::string("-"); // below the gate: silence
            char b[16];
            std::snprintf(b, sizeof b, "%.1f", *v);
            return std::string(b);
        };
        const float y1 = std::round(t.loudness.y + 4 * s);
        const float y2 = std::round(t.loudness.Bottom() - small_->LineHeight() - 2 * s);
        smallBold_->Draw(list_, {t.loudness.x, y1}, "LUFS", theme::Sk().textFaint);
        small_->Draw(list_, {t.loudness.x + smallBold_->Measure("LUFS") + std::round(6 * s), y1}, fmt(loudness_->ShortTermLufs()), theme::Sk().textDim);
        const std::optional<double> tp = loudness_->TruePeakDbtp();
        const std::string line2 = "I " + fmt(loudness_->IntegratedLufs()) + "  TP " + fmt(tp);
        small_->Draw(list_, {t.loudness.x, y2}, line2, tp && *tp > -1.0 ? theme::Sk().warning : theme::Sk().textFaint);
        if (pointer_.StateOf(lid) == ui::ControlState::Hover) DrawTooltip(p, t.loudness, LoudnessText(true));
    }

    // Master meter with its label.
    if (!t.meterLabel.Empty()) {
        const float lw2 = smallBold_->Measure("MASTER");
        smallBold_->Draw(list_, {std::round(t.meterLabel.Right() - lw2), CentredY(t.meterLabel, *smallBold_)}, "MASTER",
                         theme::Sk().textDim);
    }
    if (!t.meter.Empty()) {
        const float barH = std::floor((t.meter.h - line) * 0.5f);
        ui::DrawMeter(p, {t.meter.x, t.meter.y, t.meter.w, barH}, meterLeft_, masterPeakL_.Value(), st, false);
        ui::DrawMeter(p, {t.meter.x, t.meter.y + barH + line, t.meter.w, barH}, meterRight_, masterPeakR_.Value(), st, false);
    }
}

// --- Panel chrome -----------------------------------------------------------------

void DawApp::DrawPanelChrome(ui::Painter& p, const PanelRect& panel) {
    const float s = scale_;
    p.Fill(panel.frame, theme::Sk().panelBody);
    if (panel.id != PanelId::Mixer && panel.id != PanelId::Playlist) DrawPanelImage(p, "panels", panel.body, 0.0f);
    p.Fill(panel.header, theme::Sk().panelHeader);
    float x = panel.header.x + std::round(10 * s);
    const float icon = std::round(16 * s);
    const model::View view = ViewOf(panel.id);
    DrawPanelIcon(p, view, {x, std::round(panel.header.y + (panel.header.h - icon) * 0.5f), icon, icon}, theme::Sk().textDim);
    x += icon + std::round(8 * s);
    x += smallBold_->Draw(list_, {x, CentredY(panel.header, *smallBold_)}, PanelTitle(panel.id), theme::Sk().text) + std::round(10 * s);
    // What the panel is showing.
    const model::Project& doc = undo_.Document();
    std::string info;
    if (panel.id == PanelId::ChannelRack || panel.id == PanelId::PianoRoll) {
        if (const model::Pattern* pat = doc.FindPattern(controller_.SelectedPattern())) info = pat->name;
        if (panel.id == PanelId::PianoRoll) {
            if (const auto sel = controller_.SelectedTrack()) {
                if (const model::Track* tr = doc.FindTrack(*sel)) info += "  -  " + tr->name;
            }
        }
    } else if (panel.id == PanelId::Playlist) {
        info = songMode_ ? "Song" : "Arrangement";
    }
    const std::string infoText = FitText(*small_, info, panel.header.w * 0.4f);
    if (panel.id == PanelId::ChannelRack && !infoText.empty()) {
        // The Channel Rack's pattern: drag it onto the Playlist.
        const ui::Rect grab{x - std::round(6 * s), panel.header.y + std::round(3 * s), small_->Measure(infoText) + std::round(12 * s),
                            panel.header.h - std::round(6 * s)};
        const ui::WidgetId gid = ui::MakeWidgetId(kWBrowserDrag, 1);
        Interact(gid, grab, [this](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::DragStart) PlStartDrop(model::ClipKind::Pattern, controller_.SelectedPattern(), 0);
            if (e.kind == ui::PointerEventKind::Drag) PlDropMoved(e);
            if (e.kind == ui::PointerEventKind::DragEnd) PlFinishDrop();
        });
        const ui::ControlState gs = pointer_.StateOf(gid);
        if (gs != ui::ControlState::Normal) {
            p.FillRound(grab, 4 * s, gs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().rowHover);
            if (gs == ui::ControlState::Hover) DrawTooltip(p, grab, "Drag this pattern onto the Playlist");
        }
    }
    small_->Draw(list_, {x, CentredY(panel.header, *small_)}, infoText, theme::Sk().textDim);

    // Close button (toggles the panel, same as its key).
    const float cb = panel.header.h - std::round(8 * s);
    const ui::Rect close{panel.header.Right() - cb - std::round(6 * s), panel.header.y + std::round(4 * s), cb, cb};

    // The Channel Rack's swing knob (FL Studio's): every second step later.
    if (panel.id == PanelId::ChannelRack) {
        const float kr = std::round(std::min(9.0f * s, panel.header.h * 0.36f));
        const ui::Point kc{close.x - std::round(14 * s) - kr, panel.header.y + panel.header.h * 0.5f};
        const int pct = static_cast<int>(std::lround(doc.swing * 100.0f));
        const std::string text = "Swing " + std::to_string(pct) + "%";
        const float tw = small_->Measure(text);
        small_->Draw(list_, {kc.x - kr - std::round(8 * s) - tw, CentredY(panel.header, *small_)}, text,
                     doc.swing > 0.0f ? theme::Sk().text : theme::Sk().textDim);
        DrawLabelledKnob(p, ui::MakeWidgetId(kWRackSwing), kc, kr, doc.swing, false, theme::Sk().accent,
                         text + "  -  every second step later (Shift: fine), double-click: straight", [this](const ui::PointerEvent& e) {
                             switch (e.kind) {
                             case ui::PointerEventKind::DragStart:
                                 undo_.BreakMerge();
                                 dragStartValue_ = undo_.Document().swing;
                                 break;
                             case ui::PointerEventKind::Drag: {
                                 const float v = ui::KnobDragValue(dragStartValue_, e.dy, std::round(160 * scale_), (e.mods & model::kModShift) != 0);
                                 if (auto edit = model::MakeSetSwing(undo_.Document(), v)) {
                                     undo_.Do(std::move(edit), true);
                                     SyncWithDocument();
                                 }
                                 break;
                             }
                             case ui::PointerEventKind::DoubleClick:
                                 if (auto edit = model::MakeSetSwing(undo_.Document(), 0.0f)) {
                                     undo_.Do(std::move(edit));
                                     SyncWithDocument();
                                 }
                                 break;
                             case ui::PointerEventKind::Wheel:
                                 if (auto edit = model::MakeSetSwing(undo_.Document(), undo_.Document().swing + (e.wheel > 0 ? 0.05f : -0.05f))) {
                                     undo_.Do(std::move(edit), true);
                                     SyncWithDocument();
                                 }
                                 break;
                             default: break;
                             }
                         });
    }
    const ui::WidgetId id = ui::MakeWidgetId(kWPanelClose, static_cast<std::uint32_t>(panel.id));
    Interact(id, close, [this, view](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) ToggleView(view);
    });
    const ui::ControlState cs = pointer_.StateOf(id);
    if (cs != ui::ControlState::Normal) p.FillRound(close, 5 * s, cs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().cardHover);
    const float a = std::round(4 * s);
    const ui::Point c{close.x + close.w * 0.5f, close.y + close.h * 0.5f};
    const ui::Color xc = cs == ui::ControlState::Normal ? theme::Sk().textFaint : theme::Sk().text;
    p.Line({c.x - a, c.y - a}, {c.x + a, c.y + a}, std::max(1.5f, 1.5f * s), xc);
    p.Line({c.x - a, c.y + a}, {c.x + a, c.y - a}, std::max(1.5f, 1.5f * s), xc);
    if (cs == ui::ControlState::Hover) DrawTooltip(p, close, std::string("Close (") + ViewKey(view) + ")");
}

// --- Browser ----------------------------------------------------------------------

void DawApp::DrawBrowser(ui::Painter& p, const ui::Rect& r) {
    const float s = scale_;
    p.Fill(r, theme::Sk().browser);
    DrawPanelImage(p, "browser", r, 0.0f);
    const float rowH = std::round(theme::Sk().browserRowHeight * s);
    const float pad = std::round(10 * s);
    SetClip(r);
    Interact(ui::MakeWidgetId(kWBrowserBack), r, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Wheel) browserScroll_ -= e.wheel * std::round(3 * theme::Sk().browserRowHeight * scale_);
    });

    // Gather the sections. Patterns and takes can be dragged onto the Playlist.
    struct Item {
        std::string title, hint;
        ui::Color dot;
        std::function<void()> open;
        std::string tip;
        bool draggable = false;
        model::ClipKind kind = model::ClipKind::Pattern;
        std::uint32_t patternId = 0, trackId = 0;
        std::function<void()> doubleOpen = nullptr; // double-click (a sample: add a channel playing it)
        std::function<void()> menu = nullptr;       // right-click (a plugin: its status in the plugin list)
    };
    constexpr std::size_t kSections = 6;
    std::vector<Item> sections[kSections];
    if (projectListStale_) {
        projectList_ = model::ListProjects(model::DefaultProjectsRoot()); // disk: only when something changed
        projectListStale_ = false;
    }
    for (const auto& folder : projectList_) {
        const std::string name = folder.filename().string();
        const bool current = folder == projectDir_;
        sections[0].push_back({name, current ? "open" : "", current ? theme::Sk().accent : theme::Sk().textFaint,
                               [this, folder] {
                                   if (folder == projectDir_) return;
                                   if (ConfirmDiscard("browser.open:" + folder.string(), "open another project")) LoadFrom(folder);
                               },
                               current ? "The open project" : "Open " + name});
    }
    for (const model::Pattern& pt : undo_.Document().patterns) {
        const std::uint32_t pid = pt.id;
        const bool current = pid == controller_.SelectedPattern();
        Item item{pt.name, current ? "current" : "", theme::PaletteColor(pt.color), [this, pid] { controller_.SelectPattern(pid); },
                  "Click to edit - drag onto the Playlist to place it"};
        item.draggable = true;
        item.patternId = pid;
        sections[1].push_back(std::move(item));
    }
    for (const model::Track& t : undo_.Document().tracks) {
        if (!t.take) continue;
        const std::uint32_t id = t.id;
        const std::string file = std::filesystem::path(*t.take).filename().string();
        Item item{file, t.name, theme::PaletteColor(t.color), [this, id] { controller_.Select(id); },
                  "Take of " + t.name + " - drag onto the Playlist to place it"};
        item.draggable = true;
        item.kind = model::ClipKind::Audio;
        item.trackId = id;
        sections[2].push_back(std::move(item));
    }
    // Our own effects come first in Effects.
    for (const dsp::EffectType& t : dsp::EffectTypes()) {
        const std::string typeId = t.id;
        sections[4].push_back({t.name, "Built-in", theme::Sk().textFaint,
                               [this, typeId] {
                                   model::InsertSlot slot;
                                   slot.effect = typeId;
                                   const model::InsertOwner owner = controller_.SelectedOwner();
                                   controller_.AddInsert(slot);
                                   if (auto id = controller_.SelectedInsert()) {
                                       SyncWithDocument();
                                       OpenInsertEditor(owner, *id);
                                   }
                               },
                               std::string("Add ") + t.name + " to the selected Mixer strip's effects"});
    }
#if RGSDAW_HAVE_PLUGINS
    {
        std::lock_guard lock(scanMutex_);
        for (const plugins::PluginInfo& pi : scanResult_.plugins) {
            model::PluginRef ref{pi.path, pi.id, pi.name};
            // The dot shows what the plugin list says about it.
            const model::PluginStatusEntry* known = pluginStatus_.Find(pi.id);
            const model::PluginStatus status = known != nullptr ? known->status : model::PluginStatus::Untested;
            const ui::Color dot = status == model::PluginStatus::Works            ? theme::Sk().good
                                  : status == model::PluginStatus::WorksWithNotes ? theme::Sk().warning
                                  : status == model::PluginStatus::Crashes || status == model::PluginStatus::Blocked
                                      ? theme::Sk().danger
                                      : theme::Sk().textFaint;
            std::string statusTip = std::string("\n") + std::string(model::StatusLabel(status));
            if (known != nullptr && !known->note.empty()) statusTip += ": " + known->note;
            statusTip += " - right-click to change";
            const auto menu = [this, ref] { PluginStatusMenu(ref); };
            if (status == model::PluginStatus::Blocked) {
                sections[plugins::IsInstrument(pi) ? 3 : 4].push_back(
                    {pi.name, "Blocked", dot, [this, name = pi.name] { pluginNote_ = name + " is blocked in the plugin list (right-click to change)"; },
                     "Blocked: it never loads on this machine" + statusTip, false, model::ClipKind::Pattern, 0, 0, nullptr, menu});
                continue;
            }
            if (plugins::IsInstrument(pi)) {
                // Instruments make a new channel, as dropping one in FL Studio's Channel Rack does.
                sections[3].push_back({pi.name, plugins::FormatOf(pi.path), dot, [this, ref] { controller_.AddInstrumentChannel(ref); },
                                       "Add a channel playing " + pi.name + WindowsNote(pi) + statusTip, false, model::ClipKind::Pattern,
                                       0, 0, nullptr, menu});
            } else {
                sections[4].push_back({pi.name, plugins::FormatOf(pi.path), dot,
                                       [this, ref] {
                                           model::InsertSlot slot;
                                           slot.plugin = ref;
                                           controller_.AddInsert(slot);
                                       },
                                       "Add " + pi.name + " to the selected Mixer strip's effects" + WindowsNote(pi) + statusTip, false,
                                       model::ClipKind::Pattern, 0, 0, nullptr, menu});
            }
        }
    }
#endif
    // Samples: click to hear it, double-click to add a channel playing it.
    for (const auto& [file, where] : SampleList()) {
        Item item{file.stem().string(), where, theme::Sk().textFaint, [this, file] { PreviewSample(file); },
                  "Click to hear it - double-click to add a channel playing it"};
        const std::filesystem::path f = file;
        item.doubleOpen = [this, f] { AddSampleChannel(f); };
        sections[5].push_back(std::move(item));
    }
    const char* titles[kSections] = {"Projects", "Patterns", "Takes", "Instruments", "Effects", "Samples"};

    // Content height, then clamp the scroll.
    float content = 0;
    for (std::size_t i = 0; i < kSections; ++i) {
        content += rowH;
        if (browserOpen_[i]) content += rowH * static_cast<float>(std::max<std::size_t>(sections[i].size(), 1));
    }
    browserScroll_ = ui::ClampScroll(browserScroll_, content + pad, r.h);
    float y = r.y + std::round(4 * s) - browserScroll_;
    for (std::size_t i = 0; i < kSections; ++i) {
        // Section header with a chevron and a count.
        const ui::Rect head{r.x, y, r.w, rowH};
        const ui::WidgetId hid = ui::MakeWidgetId(kWBrowserSection, static_cast<std::uint32_t>(i));
        Interact(hid, head, [this, i](const ui::PointerEvent& e) {
            if (e.kind == ui::PointerEventKind::Click) {
                browserOpen_[i] = !browserOpen_[i];
                if (i == 0) projectListStale_ = true; // reopening refreshes the list
            }
            if (e.kind == ui::PointerEventKind::Wheel) browserScroll_ -= e.wheel * std::round(3 * theme::Sk().browserRowHeight * scale_);
        });
        const ui::ControlState hs = pointer_.StateOf(hid);
        if (hs != ui::ControlState::Normal) p.Fill(head, hs == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().rowHover);
        const float cx = head.x + pad + 4 * s;
        const float cy = head.y + head.h * 0.5f;
        const float a = 3.5f * s;
        const float lw = std::max(1.5f, 1.5f * s);
        if (browserOpen_[i]) {
            p.Line({cx - a, cy - a * 0.5f}, {cx, cy + a * 0.5f}, lw, theme::Sk().textDim);
            p.Line({cx, cy + a * 0.5f}, {cx + a, cy - a * 0.5f}, lw, theme::Sk().textDim);
        } else {
            p.Line({cx - a * 0.5f, cy - a}, {cx + a * 0.5f, cy}, lw, theme::Sk().textDim);
            p.Line({cx + a * 0.5f, cy}, {cx - a * 0.5f, cy + a}, lw, theme::Sk().textDim);
        }
        const float tx = head.x + pad + 16 * s;
        const float tw = smallBold_->Draw(list_, {tx, CentredY(head, *smallBold_)}, titles[i], theme::Sk().text);
        small_->Draw(list_, {tx + tw + 8 * s, CentredY(head, *small_)}, std::to_string(sections[i].size()), theme::Sk().textFaint);
        y += rowH;
        if (!browserOpen_[i]) continue;
        if (sections[i].empty()) {
            const char* empties[kSections] = {"No saved projects yet", "No patterns", "No takes in this project", "Scanning or none found",
                                              "Scanning or none found", "No WAVs in ~/Music/Samples"};
            const char* empty = empties[i];
            small_->Draw(list_, {tx, CentredY({r.x, y, r.w, rowH}, *small_)}, empty, theme::Sk().textFaint);
            y += rowH;
            continue;
        }
        for (std::size_t k = 0; k < sections[i].size(); ++k) {
            const Item& it = sections[i][k];
            const ui::Rect row{r.x, y, r.w, rowH};
            y += rowH;
            if (row.Bottom() < r.y || row.y > r.Bottom()) continue;
            const ui::WidgetId iid = ui::MakeWidgetId(kWBrowserItem, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(k));
            const auto open = it.open;
            const auto doubleOpen = it.doubleOpen;
            const auto menu = it.menu;
            const bool draggable = it.draggable;
            const model::ClipKind kind = it.kind;
            const std::uint32_t pid = it.patternId, tid = it.trackId;
            Interact(iid, row, [this, open, doubleOpen, menu, draggable, kind, pid, tid](const ui::PointerEvent& e) {
                if (e.kind == ui::PointerEventKind::Click && open) open();
                if (e.kind == ui::PointerEventKind::RightClick && menu) menu();
                if (e.kind == ui::PointerEventKind::DoubleClick && doubleOpen) doubleOpen();
                if (e.kind == ui::PointerEventKind::Wheel) browserScroll_ -= e.wheel * std::round(3 * theme::Sk().browserRowHeight * scale_);
                if (!draggable) return;
                if (e.kind == ui::PointerEventKind::DragStart) PlStartDrop(kind, pid, tid);
                if (e.kind == ui::PointerEventKind::Drag) PlDropMoved(e);
                if (e.kind == ui::PointerEventKind::DragEnd) PlFinishDrop();
            });
            const ui::ControlState is = pointer_.StateOf(iid);
            if (is != ui::ControlState::Normal) p.Fill(row, is == ui::ControlState::Pressed ? theme::Sk().wellPressed : theme::Sk().rowHover);
            p.Circle({tx + 3 * s, row.y + row.h * 0.5f}, 3 * s, it.dot);
            // The name comes first: when it doesn't fit beside the hint, the hint
            // shortens to its last word ("CLAP Win" -> "Win"), then goes.
            const float nameRoom = row.w - (tx + 14 * s - row.x) - pad;
            const float titleW = regular_->Measure(it.title);
            std::string hint = it.hint;
            auto fits = [&](const std::string& h) { return h.empty() || titleW + small_->Measure(h) + 8 * s <= nameRoom; };
            if (!fits(hint)) {
                const auto space = hint.rfind(' ');
                hint = space == std::string::npos ? std::string() : hint.substr(space + 1);
                if (!fits(hint)) hint.clear();
            }
            const float hintW = hint.empty() ? 0.0f : small_->Measure(hint);
            const float room = nameRoom - (hintW > 0 ? hintW + 8 * s : 0);
            regular_->Draw(list_, {tx + 14 * s, CentredY(row, *regular_)}, FitText(*regular_, it.title, room),
                           is == ui::ControlState::Normal ? theme::Sk().textDim : theme::Sk().text);
            if (!hint.empty()) small_->Draw(list_, {row.Right() - pad - hintW, CentredY(row, *small_)}, hint, theme::Sk().textFaint);
            if (is == ui::ControlState::Hover) DrawTooltip(p, row, it.tip);
        }
    }
    ClearClip();
}

// --- Status bar -------------------------------------------------------------------

void DawApp::DrawStatusBar(ui::Painter& p, const ui::Rect& r) {
    const float s = scale_;
    const float pad = std::round(theme::Sk().padding * s);
    p.Fill(r, theme::Sk().toolbar);
    DrawPanelImage(p, "statusBar", r, 0.0f, "toolbar");
    const float midY = r.y + r.h * 0.5f;
    const float textY = CentredY(r, *small_);
    std::string input = "No input";
    if (device_) {
        const std::string selected = device_->SelectedInputDevice();
        input = "In: " + (selected.empty() ? std::string("none") : selected) + " (" + std::to_string(device_->InputChannels()) + ")";
    }
    const std::string sep = "   \xC2\xB7   "; // middle dot
    const std::string right = input + sep + "GPU " + renderer_->DriverName();
    float rx = r.Right() - pad - small_->Measure(right);
    small_->Draw(list_, {rx, textY}, right, theme::Sk().textFaint);
    rx -= small_->Measure(sep);
    small_->Draw(list_, {rx, textY}, sep, theme::Sk().textFaint);
    rx -= small_->Measure(audioStatus_);
    const float dot = std::round(6 * s);
    small_->Draw(list_, {rx, textY}, audioStatus_, audioRunning_ ? theme::Sk().textDim : theme::Sk().warning);
    p.Circle({rx - dot - std::round(4 * s), midY}, dot * 0.5f, audioRunning_ ? theme::Sk().good : theme::Sk().warning);
    const float rightEdge = rx - dot - std::round(20 * s);

    float x = pad;
    const ui::WidgetId pid = ui::MakeWidgetId(kWPalette);
    const float capW = smallBold_->Measure("Ctrl K") + std::round(12 * s);
    const ui::Rect paletteHit{x - 4 * s, r.y, capW + small_->Measure("Commands") + 16 * s, r.h};
    Interact(pid, paletteHit, [this](const ui::PointerEvent& e) {
        if (e.kind == ui::PointerEventKind::Click) RunControl("app.palette_button");
    });
    if (pointer_.StateOf(pid) != ui::ControlState::Normal) p.FillRound(paletteHit.Inset(3 * s), 4 * s, theme::Sk().rowHover);
    x += DrawKeycap(p, x, midY, "Ctrl K") + std::round(7 * s);
    x += small_->Draw(list_, {x, textY}, "Commands", theme::Sk().textDim) + std::round(18 * s);
    std::string note = undo_.CanUndo() ? undo_.UndoName() : "Nothing to undo";
    if (!pluginNote_.empty()) note += sep + pluginNote_;
    if (!settingsNote_.empty()) note += sep + settingsNote_;
    if (!skinNote_.empty()) note += sep + skinNote_;
    if (undo_.CanUndo()) x += DrawKeycap(p, x, midY, "Ctrl Z") + std::round(7 * s);
    small_->Draw(list_, {x, textY}, FitText(*small_, note, rightEdge - x), undo_.CanUndo() ? theme::Sk().textDim : theme::Sk().textFaint);
}

// --- Shared knob with a tooltip ----------------------------------------------------

void DawApp::DrawLabelledKnob(ui::Painter& p, ui::WidgetId id, ui::Point centre, float radius, float value, bool bipolar,
                              ui::Color color, const std::string& tip, std::function<void(const ui::PointerEvent&)> handler) {
    const float s = scale_;
    const ui::Rect hit{centre.x - radius - 3 * s, centre.y - radius - 3 * s, 2 * radius + 6 * s, 2 * radius + 6 * s};
    Interact(id, hit, std::move(handler));
    const ui::ControlState cs = pointer_.StateOf(id);
    ui::DrawKnob(p, centre, radius, value, bipolar, color, cs, Style());
    if (cs != ui::ControlState::Normal) DrawTooltip(p, hit, tip);
}

} // namespace rgsdaw::app
