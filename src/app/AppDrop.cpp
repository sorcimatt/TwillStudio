// Files dropped on a computer's window (App.h, take_dropped):
//   .twill               opens the song (dropped twice, a few seconds apart, if the open one has
//                        unsaved changes)
//   .syx                 a DX7 bank for the current track (a synth track goes to the 6-op FM engine)
//   .wav .aif .flac      the sample of the current sampler track, or of a kit's selected pad
// A bank or sample from outside the data folder is copied into banks/Dropped or samples/Dropped
// first, so the song keeps finding it (and it goes to the handheld with the rest of the folder).
#include <algorithm>
#include <cctype>

#include "app/App.h"
#include "app/InstrumentView.h"
#include "model/FmBank.h"
#include "model/ProjectFile.h"

namespace twill {

namespace {

std::string lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string base_name(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string extension(const std::string& path) {
  const std::string name = base_name(path);
  const size_t dot = name.find_last_of('.');
  return dot == std::string::npos ? std::string() : lower(name.substr(dot));
}

bool non_ascii(const std::string& s) {
  for (char c : s)
    if (static_cast<unsigned char>(c) >= 0x80) return true;
  return false;
}

}  // namespace

std::string App::copy_into_data(const std::string& path, const char* folder, std::string& error) {
  // Inside the data folder already: used where it is, by its path from the folder.
  const std::string data = p_.data_dir();
  if (lower(path).compare(0, data.size(), lower(data)) == 0) return path.substr(data.size());
  std::vector<uint8_t> bytes;
  if (!p_.read_file(path.c_str(), bytes)) {
    error = non_ascii(path) ? "Can't open " + base_name(path) + ": rename it (or its folder) without accented letters"
                            : "Can't read " + base_name(path);
    return "";
  }
  p_.make_dir(folder);
  const std::string name = base_name(path);
  const size_t dot = name.find_last_of('.');
  const std::string stem = dot == std::string::npos ? name : name.substr(0, dot);
  const std::string ext = dot == std::string::npos ? std::string() : name.substr(dot);
  // The same name: the same file again is used as it is; another file gets "<name> 2", "<name> 3"...
  for (int n = 1; n < 100; ++n) {
    const std::string rel = std::string(folder) + "/" + (n == 1 ? name : stem + " " + std::to_string(n) + ext);
    std::vector<uint8_t> there;
    if (p_.read_file(rel.c_str(), there)) {
      if (there == bytes) return rel;
      continue;
    }
    if (!p_.write_file(rel.c_str(), bytes)) {
      error = "Couldn't copy " + name + " into " + folder;
      return "";
    }
    p_.log("dropped: %s copied to %s", path.c_str(), rel.c_str());
    return rel;
  }
  error = "Too many files called " + name + " in " + folder;
  return "";
}

void App::take_dropped(const std::string& path) {
  const std::string ext = extension(path), name = base_name(path);
  p_.log("dropped: %s", path.c_str());
  if (quit_menu_ || name_edit_ || instrument_->recorder_open()) {
    message("Finish what's open first, then drop " + name + " again");
    return;
  }
  if (ext == ".twill") {
    std::vector<uint8_t> bytes;
    Project p;
    std::string error;
    if (!p_.read_file(path.c_str(), bytes)) {
      message(non_ascii(path) ? "Can't open " + name + ": rename it (or its folder) without accented letters"
                              : "Can't read " + name);
      return;
    }
    if (!load_project(bytes.data(), bytes.size(), p, error) || p.tracks.empty()) {
      message("Couldn't open " + name + (error.empty() ? std::string() : ": " + error));
      return;
    }
    if (has_unsaved_changes() && !confirm_twice("open dropped", "Unsaved changes: drop " + name + " again to open it"))
      return;
    if (inspector_open()) close_inspector();
    replace_project(std::move(p));
    const std::string data = p_.data_dir() + "projects/";
    const bool kept = lower(path).compare(0, data.size(), lower(data)) == 0;
    message("Opened \"" + project_.name + "\"" + (kept ? std::string() : ": Ctrl+S keeps it in projects"));
    return;
  }
  const bool bank = is_fm_bank_file(name);
  const bool sample = ext == ".wav" || ext == ".aif" || ext == ".aiff" || ext == ".flac";
  if (!bank && !sample) {
    message("Can't use " + name + ": drop a song (.twill), a DX7 bank (.syx) or a sample (.wav)");
    return;
  }
  if (project_.tracks.empty()) return;
  const int t = track_;
  Track tr = project_.tracks[size_t(t)];
  std::string error;
  if (bank) {
    if (tr.instrument != InstrumentType::Macro) {
      message("A bank needs a synth track: pick one, then drop " + name + " again");
      return;
    }
    const std::string rel = copy_into_data(path, "banks/Dropped", error);
    if (rel.empty() || !load_fm_bank(rel, &error)) {
      message(error.empty() ? "Can't use " + name : error);
      return;
    }
    if (tr.macro.engine < 2 || tr.macro.engine > 4) tr.macro.engine = 2;  // the 6-op FM engine
    tr.fm_bank = rel;
    history_.change_track(t, tr);
    show(View::Instrument);
    message("Bank \"" + fm_bank_title(rel) + "\" on " + tr.name + ": pick a sound with Patch");
    return;
  }
  if (tr.instrument != InstrumentType::Sampler || tr.sampler.mode == SamplerMode::Multi) {
    message(tr.instrument != InstrumentType::Sampler ? "A sample needs a sampler track: pick one, then drop " + name + " again"
                                                     : "This track plays a multisample: drop " + name + " on another sampler");
    return;
  }
  const std::string rel = copy_into_data(path, "samples/Dropped", error);
  if (rel.empty() || !load_sample(rel, &error)) {
    message(error.empty() ? "Can't use " + name : error);
    return;
  }
  std::string where;
  if (tr.sampler.mode == SamplerMode::Kit) {
    const int k = std::max(0, std::min(kKitSlots - 1, instrument_->kit_slot()));
    tr.sampler.kit[k].sample = rel;
    where = " on pad " + std::to_string(k + 1);
  } else {
    tr.sampler.sample = rel;
    const int root = InstrumentView::root_in_name(rel);
    if (root >= 0) tr.sampler.root = root;
  }
  history_.change_track(t, tr);
  show(View::Instrument);
  message("\"" + name + "\" on " + tr.name + where);
}

}  // namespace twill
