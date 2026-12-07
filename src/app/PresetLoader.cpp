#include "app/PresetLoader.h"

#include <algorithm>
#include <cstdio>

namespace twill {

bool load_sf2_index(Platform& p, const std::string& file, Sf2Index& out, std::string& error) {
  const std::string name = file.substr(file.find_last_of('/') + 1);
  std::vector<uint8_t> first;
  if (!p.read_file_range(file.c_str(), 0, 1, first)) {
    error = "SoundFont \"" + name + "\" isn't in the soundfonts folder: put it back there to hear this track";
    return false;
  }
  const RangeReader read = [&p, &file](uint64_t offset, size_t size, std::vector<uint8_t>& out_bytes) {
    return p.read_file_range(file.c_str(), offset, size, out_bytes);
  };
  std::string why;
  if (!read_sf2_index(read, out, why)) {
    error = "Can't play " + name + ": " + why;
    return false;
  }
  return true;
}

std::shared_ptr<const SampleData> read_sample(Platform& p, const std::string& path, std::string& error,
                                              const Sf2Index* index) {
  std::string file;
  int left = 0, right = -1;
  if (parse_sf2_sample_ref(path, file, left, right)) {
    Sf2Index own;
    if (!index) {
      if (!load_sf2_index(p, file, own, error)) return nullptr;
      index = &own;
    }
    const RangeReader read = [&p, &file](uint64_t offset, size_t size, std::vector<uint8_t>& out) {
      return p.read_file_range(file.c_str(), offset, size, out);
    };
    return read_sf2_sample(*index, read, path, error);
  }
  std::vector<uint8_t> bytes;
  if (!p.read_file(path.c_str(), bytes)) {
    error = "Can't read " + path;
    return nullptr;
  }
  return decode_sample(bytes.data(), bytes.size(), path.substr(path.find_last_of('/') + 1), error);
}

PresetLoader::~PresetLoader() {
  if (thread_.joinable()) thread_.join();
}

void PresetLoader::start(Job job) {
  if (running_) return;
  if (thread_.joinable()) thread_.join();
  job_ = std::move(job);
  result_ = Result();
  result_.path = job_.path;
  done_ = 0;
  total_ = 0;
  finished_ = false;
  running_ = true;
  if (threaded_) thread_ = std::thread([this] { run(); });
  else run();
}

bool PresetLoader::take(Result& out) {
  if (!running_ || !finished_.load()) return false;
  if (thread_.joinable()) thread_.join();
  out = std::move(result_);
  result_ = Result();
  job_.have.clear();
  running_ = false;
  return true;
}

void PresetLoader::wait() {
  if (thread_.joinable()) thread_.join();
}

void PresetLoader::run() {
  Result& r = result_;
  auto finish = [&](const std::string& error) {
    if (!error.empty()) {
      r.error = error;
      r.preset.reset();
      r.samples.clear();
    }
    finished_ = true;
  };
  auto m = std::make_shared<Multisample>();
  std::string err;
  Platform& p = p_;
  // A SoundFont preset: its zones from the file's index, its samples each by its own byte range.
  std::string sf2_file;
  int bank = 0, program = 0;
  Sf2Index sf2;
  const bool soundfont = parse_sf2_preset_ref(job_.path, sf2_file, bank, program);
  char too_big[160];
  std::snprintf(too_big, sizeof too_big,
                "Too big for this device: its samples need more than the %zu MB left for samples", job_.budget >> 20);
  if (soundfont) {
    if (!load_sf2_index(p_, sf2_file, sf2, err)) return finish(err);
    if (!sf2_preset_multisample(sf2, sf2_file, bank, program, *m, err)) return finish(err);
    // What it will take is known before a byte of it is read.
    if (job_.budget && sf2_preset_bytes(sf2, *m) > job_.budget) return finish(too_big);
  } else {
    std::vector<uint8_t> bytes;
    if (!p_.read_file(job_.path.c_str(), bytes)) return finish("Can't read " + job_.path);
    const IncludeReader includes = [&p](const std::string& path, std::string& text) {
      std::vector<uint8_t> b;
      if (!p.read_file(path.c_str(), b)) return false;
      text.assign(b.begin(), b.end());
      return true;
    };
    if (!read_multisample(job_.path, std::string(bytes.begin(), bytes.end()), *m, err, includes)) return finish(err);
  }
  r.preset = m;
  // Each sample once, though several zones may play it.
  std::vector<std::string> files;
  for (const Zone& z : m->zones)
    if (!r.samples.count(z.sample) && std::find(files.begin(), files.end(), z.sample) == files.end())
      files.push_back(z.sample);
  total_ = int(files.size());
  size_t added = 0;
  for (const std::string& f : files) {
    auto had = job_.have.find(f);
    if (had != job_.have.end()) {
      r.samples[f] = had->second;
    } else {
      std::string why;
      std::shared_ptr<const SampleData> s = read_sample(p_, f, why, soundfont ? &sf2 : nullptr);
      if (s) {
        added += s->bytes();
        r.samples[f] = s;
      } else {
        r.sample_errors[f] = why;
      }
      if (job_.budget && added > job_.budget) return finish(too_big);
    }
    ++done_;
  }
  for (const Zone& z : m->zones) r.missing += r.samples.count(z.sample) ? 0 : 1;
  if (r.missing == int(m->zones.size())) return finish("None of its samples could be read");
  finish("");
}

}  // namespace twill
