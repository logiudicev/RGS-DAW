// MIDI keyboards in the app: which are connected, and recording notes from
// them into the selected pattern (the audio side is Engine::MidiNote).

#include "DawApp.h"

#include "NoteCapture.h"

#include "rgsdaw/model/Edits.h"

#include <SDL3/SDL.h>

#include <string>

namespace rgsdaw::app {

const std::vector<std::string>& DawApp::MidiInputs() const {
    // Asking the audio server costs a round trip: every two seconds is plenty.
    const std::uint64_t now = SDL_GetTicks();
    if (midiInputsCheckedMs_ == 0 || now - midiInputsCheckedMs_ > 2000) {
        midiInputs_ = device_ ? device_->MidiInputs() : std::vector<std::string>{};
        midiInputsCheckedMs_ = now == 0 ? 1 : now;
    }
    return midiInputs_;
}

bool DawApp::CanRecordNotes() const {
    if (!device_ || MidiInputs().empty()) return false;
    const auto sel = controller_.SelectedTrack();
    if (!sel) return false;
    const model::Track* t = undo_.Document().FindTrack(*sel);
    return t != nullptr && !t->frozen && (t->instrument.has_value() || t->sampler.has_value() || t->source == model::TrackSource::TestTone);
}

void DawApp::StartNoteRecording() {
    audio::RecordedNote stale;
    while (engine_.TakeRecordedNote(stale)) {
    }
    noteRecording_ = true;
}

void DawApp::FinishNoteRecording() {
    noteRecording_ = false;
    std::vector<audio::RecordedNote> played;
    for (audio::RecordedNote n; engine_.TakeRecordedNote(n);) played.push_back(n);
    if (played.empty()) return;
    const model::Project& doc = undo_.Document();
    const std::uint32_t patternId = controller_.SelectedPattern();
    const model::Pattern* pattern = doc.FindPattern(patternId);
    if (pattern == nullptr) {
        pluginNote_ = "No pattern to record the notes into";
        return;
    }
    const double rate = device_ ? device_->SampleRate() : 48000.0;
    NoteCaptureSettings cs;
    cs.sampleRate = rate;
    cs.startBeat = recordStartBeat_;
    cs.stopBeat = FrameToBeat(doc, engine_.PositionFrames(), rate);
    cs.patternSteps = static_cast<double>(pattern->lengthSteps);
    if (songMode_) {
        if (doc.markers.loop && doc.markers.loopEndBeat > doc.markers.loopStartBeat) cs.loopBeats = doc.markers.loopEndBeat - doc.markers.loopStartBeat;
    } else {
        cs.loopBeats = static_cast<double>(pattern->lengthSteps) / model::kStepsPerBeat;
    }
    std::size_t count = 0;
    for (const auto& [trackId, notes] : NotesFromRecording(played, doc, cs)) {
        if (auto edit = model::MakeAddNotes(undo_.Document(), patternId, trackId, notes, "Record notes")) {
            undo_.Do(std::move(edit));
            count += notes.size();
        }
    }
    pluginNote_ = "Recorded " + std::to_string(count) + (count == 1 ? " note into " : " notes into ") + pattern->name;
}

} // namespace rgsdaw::app
