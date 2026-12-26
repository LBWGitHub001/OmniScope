#include "internal/session.hpp"

#include "internal/clock.hpp"
#include "internal/proto.hpp"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

namespace omniscope
{
namespace logger
{

void Session::open(const std::string & log_dir)
{
  close();
  log_dir_ = log_dir;
  if (!log_dir_.empty()) ::mkdir(log_dir_.c_str(), 0755);
}

void Session::close()
{
  std::lock_guard<std::mutex> lock(mtx_);
  if (fd_ < 0) return;
  sync_locked(true);
  ::close(fd_);
  fd_ = -1;
  path_.clear();
  last_sync_ = {};
}

bool Session::ensure_file()
{
  if (fd_ >= 0) return true;
  if (log_dir_.empty()) return false;
  path_ = log_dir_ + "/run_" + std::to_string(now_ns()) + ".rlog";
  fd_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd_ < 0) {
    std::fprintf(stderr, "[RemoteLogger] Failed to open %s\n", path_.c_str());
    path_.clear();
    return false;
  }
  uint32_t magic = kFileMagicV2;
  ::iovec v{};
  v.iov_base = &magic;
  v.iov_len = sizeof(magic);
  if (!writev_all(&v, 1)) {
    std::fprintf(stderr, "[RemoteLogger] Failed to write magic to %s\n", path_.c_str());
    ::close(fd_);
    fd_ = -1;
    path_.clear();
    return false;
  }
  last_sync_ = {};
  std::fprintf(stderr, "[RemoteLogger] local session %s\n", path_.c_str());
  return true;
}

bool Session::writev_all(const struct ::iovec * iov, int iovcnt)
{
  if (fd_ < 0 || !iov || iovcnt <= 0) return false;
  ::iovec stack_buf[8];
  std::vector<::iovec> heap_buf;
  ::iovec * vec = stack_buf;
  if (iovcnt > 8) {
    heap_buf.assign(iov, iov + iovcnt);
    vec = heap_buf.data();
  } else {
    for (int i = 0; i < iovcnt; ++i) vec[i] = iov[i];
  }

  int idx = 0;
  while (idx < iovcnt) {
    while (idx < iovcnt && vec[idx].iov_len == 0) ++idx;
    if (idx >= iovcnt) break;
    ssize_t n = ::writev(fd_, vec + idx, iovcnt - idx);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    size_t written = static_cast<size_t>(n);
    while (written > 0 && idx < iovcnt) {
      if (written < vec[idx].iov_len) {
        auto * p = static_cast<uint8_t *>(vec[idx].iov_base);
        vec[idx].iov_base = p + written;
        vec[idx].iov_len -= written;
        written = 0;
      } else {
        written -= vec[idx].iov_len;
        vec[idx].iov_len = 0;
        ++idx;
      }
    }
  }
  return true;
}

void Session::sync_locked(bool force)
{
  if (fd_ < 0) return;
  auto now = std::chrono::steady_clock::now();
  if (!force && last_sync_.time_since_epoch().count() != 0) {
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sync_);
    if (ms.count() < static_cast<int64_t>(kDiskSyncIntervalMs)) return;
  }
  int rc = 0;
  do {
#if defined(__APPLE__)
    rc = ::fsync(fd_);
#else
    rc = ::fdatasync(fd_);
#endif
  } while (rc != 0 && errno == EINTR);
  if (rc != 0) {
#if defined(__APPLE__)
    std::fprintf(stderr, "[RemoteLogger] fsync failed errno=%d\n", errno);
#else
    std::fprintf(stderr, "[RemoteLogger] fdatasync failed errno=%d\n", errno);
#endif
    return;
  }
  last_sync_ = now;
}

void Session::sync(bool force)
{
  std::lock_guard<std::mutex> lock(mtx_);
  sync_locked(force);
}

void Session::write_json(uint64_t ts, const std::string & json)
{
  write_jsons({{ts, json}});
}

void Session::write_jsons(const std::vector<std::pair<uint64_t, std::string>> & entries)
{
  if (entries.empty()) return;
  std::lock_guard<std::mutex> lock(mtx_);
  if (!ensure_file()) return;
  for (const auto & e : entries) {
    uint8_t type = kRecJson;
    uint64_t ts = e.first;
    uint32_t len = static_cast<uint32_t>(e.second.size());
    ::iovec iov[4];
    iov[0].iov_base = &type;
    iov[0].iov_len = sizeof(type);
    iov[1].iov_base = &ts;
    iov[1].iov_len = sizeof(ts);
    iov[2].iov_base = &len;
    iov[2].iov_len = sizeof(len);
    iov[3].iov_base = const_cast<char *>(e.second.data());
    iov[3].iov_len = e.second.size();
    if (!writev_all(iov, 4)) {
      std::fprintf(stderr, "[RemoteLogger] Failed to write var record\n");
      return;
    }
  }
}

void Session::write_image(uint64_t ts, const std::string & meta_json,
                          const std::vector<uint8_t> & jpeg)
{
  std::lock_guard<std::mutex> lock(mtx_);
  if (!ensure_file()) return;
  uint8_t type = kRecImg;
  uint32_t meta_len = static_cast<uint32_t>(meta_json.size());
  uint32_t jpg_len = static_cast<uint32_t>(jpeg.size());
  ::iovec iov[6];
  iov[0].iov_base = &type;
  iov[0].iov_len = sizeof(type);
  iov[1].iov_base = &ts;
  iov[1].iov_len = sizeof(ts);
  iov[2].iov_base = &meta_len;
  iov[2].iov_len = sizeof(meta_len);
  iov[3].iov_base = const_cast<char *>(meta_json.data());
  iov[3].iov_len = meta_json.size();
  iov[4].iov_base = &jpg_len;
  iov[4].iov_len = sizeof(jpg_len);
  iov[5].iov_base = const_cast<uint8_t *>(jpeg.data());
  iov[5].iov_len = jpeg.size();
  if (!writev_all(iov, 6)) {
    std::fprintf(stderr, "[RemoteLogger] Failed to write img record\n");
  }
}

}  // namespace logger
}  // namespace omniscope
