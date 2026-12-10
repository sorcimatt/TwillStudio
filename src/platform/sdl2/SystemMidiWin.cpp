// Windows: the system's MIDI API (WinMM). Every input is opened and merged; sends go to every
// output but Windows' own General MIDI synth (which would play MIDI Out tracks a second time, on
// the PC's speakers). Devices plugged in or out later are found by comparing the device lists
// every two seconds, from poll(): when they change, everything is closed and opened again.
//
// WinMM hands over each short message whole, packed in a 32-bit word, on a thread of its own;
// system exclusive isn't asked for (no buffers are given), as the other platforms skip it too. A
// device open here can't be opened by another program at the same time (a DAW), and the reverse.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "platform/sdl2/SystemMidi.h"

namespace twill {

namespace {

int64_t now_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::string utf8(const wchar_t* w) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return std::string();
  std::string s(size_t(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
  return s;
}

// A device's id (MidiMessage::source): the same for its input and output ports, from its name.
int32_t id_for(const std::string& name) {
  uint32_t h = 2166136261u;
  for (char c : midi_device_base_name(name)) h = (h ^ uint8_t(c)) * 16777619u;
  return int32_t(h & 0x7FFFFFFF);
}

bool is_gm_synth(const std::string& name) { return name.find("GS Wavetable") != std::string::npos; }

std::vector<std::string> input_names() {
  std::vector<std::string> out;
  const UINT n = midiInGetNumDevs();
  for (UINT i = 0; i < n; ++i) {
    MIDIINCAPSW caps{};
    out.push_back(midiInGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR ? utf8(caps.szPname) : std::string());
  }
  return out;
}

std::vector<std::string> output_names() {
  std::vector<std::string> out;
  const UINT n = midiOutGetNumDevs();
  for (UINT i = 0; i < n; ++i) {
    MIDIOUTCAPSW caps{};
    out.push_back(midiOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR ? utf8(caps.szPname) : std::string());
  }
  return out;
}

class WinMidi : public MidiPort {
 public:
  WinMidi() { open_all(); }
  ~WinMidi() override { close_all(); }

  void poll(std::vector<MidiMessage>& in) override {
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_scan_) {
      next_scan_ = now + std::chrono::seconds(2);
      if (input_names() != in_names_ || output_names() != out_names_) {
        close_all();
        open_all();
      }
    }
    std::lock_guard<std::mutex> lock(pending_mutex_);
    in.insert(in.end(), pending_.begin(), pending_.end());
    pending_.clear();
  }

  void send(const MidiMessage& m) override { send_except(m, -1); }

  // From the MIDI sender's thread and the UI's.
  void send_except(const MidiMessage& m, int32_t source) override {
    const DWORD packed = pack_short_midi(m);
    std::lock_guard<std::mutex> lock(devices_mutex_);
    for (const Output& o : outs_)
      if (o.id != source) midiOutShortMsg(o.handle, packed);
  }

  // "1 device: Oxygen Pro Mini", counting a device's ports, input and output as one.
  std::string describe() const override {
    std::lock_guard<std::mutex> lock(devices_mutex_);
    std::vector<std::string> names;
    auto add = [&](const std::string& name) {
      const std::string base = midi_device_base_name(name);
      for (const std::string& n : names)
        if (n == base) return;
      names.push_back(base);
    };
    for (const auto& i : ins_) add(i->name);
    for (const Output& o : outs_) add(o.name);
    if (names.empty()) return "no devices";
    std::string s = std::to_string(names.size()) + (names.size() == 1 ? " device: " : " devices: ");
    for (size_t i = 0; i < names.size(); ++i) s += (i ? ", " : "") + names[i];
    return s;
  }

 private:
  struct Input {
    WinMidi* owner;
    HMIDIIN handle = nullptr;
    std::string name;
    int32_t id = -1;
    uint8_t port = 0;  // which of the device's ports
  };
  struct Output {
    HMIDIOUT handle = nullptr;
    std::string name;
    int32_t id = -1;
  };

  void open_all() {
    in_names_ = input_names();
    out_names_ = output_names();
    std::vector<std::unique_ptr<Input>> ins;
    for (UINT i = 0; i < UINT(in_names_.size()); ++i) {
      auto in = std::make_unique<Input>();
      in->owner = this;
      in->name = in_names_[i];
      in->id = id_for(in->name);
      in->port = uint8_t(midi_device_port(in->name));
      if (midiInOpen(&in->handle, i, DWORD_PTR(&WinMidi::on_input), DWORD_PTR(in.get()), CALLBACK_FUNCTION) !=
          MMSYSERR_NOERROR)
        continue;  // gone, or open in another program
      midiInStart(in->handle);
      ins.push_back(std::move(in));
    }
    std::vector<Output> outs;
    for (UINT i = 0; i < UINT(out_names_.size()); ++i) {
      if (is_gm_synth(out_names_[i])) continue;
      Output o;
      o.name = out_names_[i];
      o.id = id_for(o.name);
      if (midiOutOpen(&o.handle, i, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) outs.push_back(o);
    }
    std::lock_guard<std::mutex> lock(devices_mutex_);
    ins_ = std::move(ins);
    outs_ = std::move(outs);
  }

  // Closed outside the lock: closing an input waits for its callbacks, which take another lock.
  void close_all() {
    std::vector<std::unique_ptr<Input>> ins;
    std::vector<Output> outs;
    {
      std::lock_guard<std::mutex> lock(devices_mutex_);
      ins.swap(ins_);
      outs.swap(outs_);
    }
    for (auto& in : ins) {
      midiInStop(in->handle);
      midiInReset(in->handle);
      midiInClose(in->handle);
    }
    for (Output& o : outs) {
      midiOutReset(o.handle);
      midiOutClose(o.handle);
    }
  }

  // On WinMM's thread: only queue the message (WinMM's own calls aren't allowed here).
  static void CALLBACK on_input(HMIDIIN, UINT msg, DWORD_PTR instance, DWORD_PTR param1, DWORD_PTR) {
    if (msg != MIM_DATA) return;
    const Input* in = reinterpret_cast<const Input*>(instance);
    MidiMessage m;
    if (!unpack_short_midi(uint32_t(param1), m)) return;
    m.source = in->id;
    m.port = in->port;
    m.time_us = now_us();
    WinMidi* self = in->owner;
    std::lock_guard<std::mutex> lock(self->pending_mutex_);
    self->pending_.push_back(m);
    if (self->pending_.size() > 4096) self->pending_.erase(self->pending_.begin(), self->pending_.end() - 4096);
  }

  mutable std::mutex devices_mutex_;
  std::vector<std::unique_ptr<Input>> ins_;
  std::vector<Output> outs_;
  std::vector<std::string> in_names_, out_names_;  // the lists when last opened
  std::mutex pending_mutex_;
  std::vector<MidiMessage> pending_;
  std::chrono::steady_clock::time_point next_scan_{};
};

}  // namespace

std::unique_ptr<MidiPort> make_system_midi() { return std::make_unique<WinMidi>(); }

}  // namespace twill
