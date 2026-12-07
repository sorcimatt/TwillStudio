#include "platform/sdl2/SyncHostPosix.h"

#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>
#include <vector>

#include <algorithm>

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace twill {

namespace {

std::string env_or(const char* name, const std::string& fallback) {
  const char* v = std::getenv(name);
  return v && *v ? std::string(v) : fallback;
}

bool read_text(const std::string& path, std::string& out, size_t max = 1 << 20) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  out.clear();
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0 && out.size() < max) out.append(buf, n);
  std::fclose(f);
  return true;
}

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

}  // namespace

SyncHostPosix::SyncHostPosix() {
  sdcard_ = env_or("SDCARD_PATH", "/mnt/SDCARD");
  platform_ = env_or("PLATFORM", "tg5040");
  userdata_ = env_or("USERDATA_PATH", sdcard_ + "/.userdata/" + platform_);
  logs_ = env_or("LOGS_PATH", userdata_ + "/logs");
  log_path_ = logs_ + "/twill-syncthing.txt";
  pak_ = env_or("TWILL_SYNCTHING_PAK", sdcard_ + "/Tools/" + platform_ + "/Syncthing.pak");
  const std::string wait = env_or("TWILL_SYNC_PC_WAIT", "");
  if (!wait.empty()) pc_wait_ = std::atof(wait.c_str());
}

bool SyncHostPosix::wifi_up() {
  const std::string prefix = env_or("TWILL_WIFI_IF", "wlan");
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return false;
  bool up = false;
  seen_.clear();
  for (ifaddrs* a = list; a; a = a->ifa_next) {
    if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || !a->ifa_name) continue;
    seen_ += (seen_.empty() ? "" : ", ") + std::string(a->ifa_name);
    if ((a->ifa_flags & IFF_UP) && !(a->ifa_flags & IFF_LOOPBACK) &&
        std::strncmp(a->ifa_name, prefix.c_str(), prefix.size()) == 0)
      up = true;
  }
  freeifaddrs(list);
  return up;
}

bool SyncHostPosix::pak_present() {
  return access((pak_ + "/bin/service-on").c_str(), R_OK) == 0 && access((pak_ + "/bin/service-off").c_str(), R_OK) == 0;
}

bool SyncHostPosix::read_config(std::string& xml) {
  return read_text(userdata_ + "/Syncthing/config/config.xml", xml);
}

bool SyncHostPosix::running() {
  DIR* d = opendir("/proc");
  if (!d) return false;
  const pid_t self = getpid();
  bool found = false;
  while (dirent* e = readdir(d)) {
    char* end = nullptr;
    const long pid = std::strtol(e->d_name, &end, 10);
    if (!end || *end || pid <= 0 || pid == self) continue;
    std::string comm;
    if (!read_text(std::string("/proc/") + e->d_name + "/comm", comm, 64)) continue;
    while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\r')) comm.pop_back();
    if (comm == "syncthing") {
      found = true;
      break;
    }
  }
  closedir(d);
  return found;
}

bool SyncHostPosix::start() { return run_script("service-on"); }

bool SyncHostPosix::stop() {
  run_script("service-off");  // killall syncthing: fails harmlessly when nothing runs
  return true;
}

// Runs the pak's script as Tools -> Syncthing does: sh <pak>/bin/<name>, from the pak's folder,
// with NextUI's paths in the environment. Only async-signal-safe calls between fork and exec (the
// app has other threads); the child gets none of the app's open files (the audio device), so
// Syncthing, which the script leaves running, holds nothing of ours.
bool SyncHostPosix::run_script(const char* name) {
  const std::string script = pak_ + "/bin/" + name;
  std::vector<std::string> env;
  bool have[4] = {false, false, false, false};
  static const char* const kVars[4] = {"SDCARD_PATH=", "PLATFORM=", "USERDATA_PATH=", "LOGS_PATH="};
  for (char** e = environ; e && *e; ++e) {
    env.emplace_back(*e);
    for (int i = 0; i < 4; ++i)
      if (std::strncmp(*e, kVars[i], std::strlen(kVars[i])) == 0) have[i] = true;
  }
  const std::string values[4] = {sdcard_, platform_, userdata_, logs_};
  for (int i = 0; i < 4; ++i)
    if (!have[i]) env.push_back(kVars[i] + values[i]);
  std::vector<char*> envp;
  for (auto& s : env) envp.push_back(&s[0]);
  envp.push_back(nullptr);
  const char* argv[] = {"sh", script.c_str(), nullptr};

  const int log_fd = open(log_path_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
  if (log_fd >= 0) {
    const std::time_t t = std::time(nullptr);
    char when[64];
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    dprintf(log_fd, "== %s  %s\n", when, script.c_str());
  }
  const int null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
  const long max_fd = std::min(sysconf(_SC_OPEN_MAX) > 0 ? sysconf(_SC_OPEN_MAX) : 1024L, 4096L);
  const pid_t pid = fork();
  if (pid == 0) {
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    struct sigaction dfl;
    std::memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    for (int sig : {SIGTERM, SIGINT, SIGPIPE, SIGCHLD, SIGHUP}) sigaction(sig, &dfl, nullptr);
    if (null_fd >= 0) dup2(null_fd, 0);
    const int out = log_fd >= 0 ? log_fd : null_fd;
    if (out >= 0) {
      dup2(out, 1);
      dup2(out, 2);
    }
    for (long fd = 3; fd < max_fd; ++fd) close(int(fd));
    if (chdir(pak_.c_str()) != 0) _exit(126);
    execve("/bin/sh", const_cast<char* const*>(argv), envp.data());
    _exit(127);
  }
  if (log_fd >= 0) close(log_fd);
  if (null_fd >= 0) close(null_fd);
  if (pid < 0) return false;
  // The scripts return at once (the start script leaves Syncthing running on its own); a first
  // start that makes Syncthing's settings waits for that. 60 s at most.
  const auto t0 = std::chrono::steady_clock::now();
  int status = 0;
  for (;;) {
    const pid_t r = waitpid(pid, &status, WNOHANG);
    if (r == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (r < 0) return errno == ECHILD;  // reaped elsewhere (SIGCHLD ignored): it ran
    if (seconds_since(t0) > 60) return true;  // still going: Syncthing may be up anyway
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

bool SyncHostPosix::http_get(int port, const std::string& path, const std::string& key, std::string& body) {
  body.clear();
  const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0) return false;
  sockaddr_in addr;
  std::memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons(uint16_t(port));
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const auto t0 = std::chrono::steady_clock::now();
  auto wait_for = [&](short events) {
    const int left = int(3000 - seconds_since(t0) * 1000);
    if (left <= 0) return false;
    pollfd p{fd, events, 0};
    return poll(&p, 1, left) == 1 && (p.revents & (events | POLLHUP));
  };
  bool ok = true;
  if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0) {
    ok = errno == EINPROGRESS && wait_for(POLLOUT);
    int err = 0;
    socklen_t len = sizeof err;
    if (ok) ok = getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
  }
  // HTTP/1.0: the answer comes whole, not in chunks, and the connection closes after it.
  const std::string req = "GET " + path + " HTTP/1.0\r\nHost: 127.0.0.1\r\nX-API-Key: " + key +
                          "\r\nConnection: close\r\n\r\n";
  for (size_t sent = 0; ok && sent < req.size();) {
    const ssize_t n = send(fd, req.data() + sent, req.size() - sent, MSG_NOSIGNAL);
    if (n > 0) sent += size_t(n);
    else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) ok = wait_for(POLLOUT);
    else ok = false;
  }
  std::string resp;
  while (ok && resp.size() < (512u << 10)) {
    char buf[8192];
    const ssize_t n = recv(fd, buf, sizeof buf, 0);
    if (n > 0) resp.append(buf, size_t(n));
    else if (n == 0) break;
    else if (errno == EAGAIN || errno == EWOULDBLOCK) ok = wait_for(POLLIN);
    else ok = false;
  }
  close(fd);
  if (!ok || resp.compare(0, 7, "HTTP/1.") != 0) return false;
  const size_t sp = resp.find(' ');
  if (sp == std::string::npos || std::atoi(resp.c_str() + sp + 1) != 200) return false;
  const size_t head_end = resp.find("\r\n\r\n");
  if (head_end == std::string::npos) return false;
  body = resp.substr(head_end + 4);
  return true;
}

std::string SyncHostPosix::resolve(const std::string& path) {
  char buf[PATH_MAX];
  std::string p = realpath(path.c_str(), buf) ? std::string(buf) : path;
  while (p.size() > 1 && p.back() == '/') p.pop_back();
  return p;
}

}  // namespace twill
