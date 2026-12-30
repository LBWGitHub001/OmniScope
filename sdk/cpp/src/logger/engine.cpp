#include "internal/engine.hpp"

#include "internal/clock.hpp"
#include "internal/proto.hpp"

#include <cstdio>
#include <ctime>
#include <exception>

namespace omniscope
{
namespace logger
{

std::string Engine::resolve_sender(const std::string & name)
{
  if (!name.empty()) return name;
  auto ns = now_ns();
  char buf[32];
  std::snprintf(buf, sizeof(buf), "dev_%04x", static_cast<uint32_t>(ns & 0xFFFF));
  return buf;
}

void Engine::init(const RemoteLogger::Config & cfg)
{
  shutdown();
  cfg_ = cfg;
  cfg_.sender_name = resolve_sender(cfg_.sender_name);

  if (cfg_.enable_local) session_.open(cfg_.log_dir);
  else session_.close();

  fps_.reset();
  tx_fps_.reset();
  mailbox_.reset();
  tx_.reset();
  img_tx_ok_ = 0;
  last_tx_stats_ = {};
  disk_abort_ = false;
  last_hb_ = {};
  last_catalog_ = {};
  {
    std::lock_guard<std::mutex> lock(var_mtx_);
    var_buf_.clear();
  }
  {
    std::lock_guard<std::mutex> lock(stream_mtx_);
    known_streams_.clear();
  }

  {
    std::lock_guard<std::mutex> lock(disk_mtx_);
    disk_q_.clear();
  }

  control_.control_port = cfg_.control_port;
  control_.beacon_port = cfg_.beacon_port;
  control_.beacon_interval_ms = cfg_.beacon_interval_ms;
  control_.head_timeout_ms = cfg_.head_timeout_ms;
  control_.sender_name = cfg_.sender_name;
  control_.app = cfg_.app.empty() ? "normal" : cfg_.app;
  data_.set_sender(cfg_.sender_name);

  remote_ok_ = false;
  if (cfg_.enable_remote) remote_ok_ = control_.start();

  running_ = true;
  disk_open_ = cfg_.enable_local;
  if (disk_open_) disk_worker_ = std::thread(&Engine::disk_loop, this);
  if (remote_ok_) ctrl_worker_ = std::thread(&Engine::ctrl_loop, this);
  var_worker_ = std::thread(&Engine::var_loop, this);
  img_worker_ = std::thread(&Engine::img_loop, this);
}

void Engine::shutdown()
{
  if (!running_.load()) return;
  {
    std::lock_guard<std::mutex> lock(var_mtx_);
    running_.store(false);
  }
  var_cv_.notify_all();
  mailbox_.wake();
  if (ctrl_worker_.joinable()) ctrl_worker_.join();
  if (var_worker_.joinable()) var_worker_.join();
  if (img_worker_.joinable()) img_worker_.join();

  // 生产者已停：等待落盘队列排空；超时则放弃剩余队列，避免磁盘卡死导致 join 永久阻塞。
  {
    std::unique_lock<std::mutex> lock(disk_mtx_);
    disk_cv_.notify_all();
    if (disk_open_.load()) {
      disk_idle_cv_.wait_for(lock, std::chrono::seconds(5),
                             [&] { return disk_q_.empty(); });
    }
    if (!disk_q_.empty()) {
      disk_abort_.store(true);
      disk_q_.clear();
    }
    disk_open_.store(false);
  }
  disk_cv_.notify_all();
  if (disk_worker_.joinable()) disk_worker_.join();
  control_.stop();
  remote_ok_ = false;
  session_.close();
}

void Engine::plot(const nlohmann::json & data)
{
  enqueue_var(data, true, false);
}

void Engine::cache(const nlohmann::json & data)
{
  enqueue_var(data, false, true);
}

void Engine::enqueue_var(const nlohmann::json & data, bool remote, bool mark_cache)
{
  if (!running_.load()) return;
  if (!data.is_object()) return;
  if (!remote && !cfg_.enable_local) return;
  uint64_t pub = 0;
  uint8_t prio = 1;
  std::string dumped;
  try {
    nlohmann::json j = data;
    pub = now_ns();
    const bool has_mark = j.contains("t_mark") && j["t_mark"].is_number();
    if (!has_mark && j.contains("ts") && j["ts"].is_number()) {
      j["t_mark"] = j["ts"];
    }
    j["ts"] = pub;
    if (mark_cache) j["_cache"] = true;
    if (!j.contains("_from")) j["_from"] = cfg_.sender_name;
    if (j.contains("level") && j["level"].is_string())
      prio = level_prio(j["level"].get<std::string>());
    dumped = j.dump();
  } catch (const std::exception & e) {
    std::fprintf(stderr, "[RemoteLogger] %s error: %s\n", mark_cache ? "cache" : "plot", e.what());
    return;
  } catch (...) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(var_mtx_);
    const size_t limit = cfg_.var_buffer_size > 0 ? cfg_.var_buffer_size : 1;
    if (var_buf_.size() >= limit) {
      auto victim = var_buf_.begin();
      for (auto it = var_buf_.begin(); it != var_buf_.end(); ++it) {
        if (it->prio < victim->prio) victim = it;
        if (victim->prio <= 1) break;
      }
      if (prio < victim->prio) return;
      if (victim == var_buf_.begin()) var_buf_.pop_front();
      else var_buf_.erase(victim);
    }
    var_buf_.push_back({pub, std::move(dumped), prio, remote});
  }
  var_cv_.notify_one();
}

uint8_t Engine::level_prio(const std::string & level)
{
  if (level == "ERROR" || level == "error" || level == "FATAL" || level == "fatal")
    return 3;
  if (level == "WARN" || level == "warn" || level == "WARNING" || level == "warning")
    return 2;
  return 1;
}

void Engine::log(const std::string & level, const std::string & msg)
{
  auto ts = now_ns();
  auto t = static_cast<time_t>(ts / 1000000000ULL);
  auto ms = (ts / 1000000ULL) % 1000;
  struct tm tm_buf{};
  ::localtime_r(&t, &tm_buf);
  char tbuf[32];
  std::strftime(tbuf, sizeof(tbuf), "%H:%M:%S", &tm_buf);
  std::fprintf(stderr, "%s.%03lu [%s] %s\n", tbuf,
               static_cast<unsigned long>(ms), level.c_str(), msg.c_str());
  if (!running_.load()) return;
  plot({{"level", level}, {"msg", msg}});
}

void Engine::plot_image(const cv::Mat & img, const nlohmann::json & meta)
{
  if (!running_.load()) return;
  if (!cfg_.enable_local && !cfg_.enable_remote) return;
  if (img.empty()) return;
  const bool meta_obj = meta.is_object();
  const auto name = meta_obj ? stream_name(meta) : std::string("default");
  note_stream(name);

  const bool want_remote =
    cfg_.enable_remote && remote_ok_ && control_.has_head() &&
    control_.image_subscribed(name);
  if (!cfg_.enable_local && !want_remote) return;

  uint64_t ts = now_ns();
  if (meta_obj && meta.contains("ts")) {
    const auto & ts_j = meta["ts"];
    if (ts_j.is_number_unsigned()) ts = ts_j.get<uint64_t>();
    else if (ts_j.is_number_integer() && ts_j.get<int64_t>() >= 0)
      ts = static_cast<uint64_t>(ts_j.get<int64_t>());
  }
  if (!fps_.select(ts, name)) return;
  nlohmann::json safe_meta = meta_obj ? meta : nlohmann::json::object();
  mailbox_.publish(ts, std::move(safe_meta), img);
}

bool Engine::poll_calib_cmd(std::string & cmd) { return control_.poll_calib_cmd(cmd); }

bool Engine::poll_json(nlohmann::json & data) { return control_.poll_json(data); }

void Engine::set_json_handler(ControlPlane::JsonHandler handler)
{
  control_.set_json_handler(std::move(handler));
}

void Engine::apply_tx_cap(const TxCap & cap)
{
  control_.set_manual_tx_cap(cap);
  tx_.set_host_cap(control_.host_tx_cap());
}

void Engine::note_stream(const std::string & name)
{
  if (name.empty()) return;
  std::lock_guard<std::mutex> lock(stream_mtx_);
  known_streams_.insert(name);
}

void Engine::maybe_send_catalog()
{
  if (!cfg_.enable_remote || !remote_ok_ || !control_.has_head()) return;
  auto now = std::chrono::steady_clock::now();
  if (last_catalog_.time_since_epoch().count() != 0) {
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_catalog_);
    if (ms.count() < static_cast<int64_t>(kImgCatalogIntervalMs)) return;
  }
  std::vector<std::string> streams;
  {
    std::lock_guard<std::mutex> lock(stream_mtx_);
    if (known_streams_.empty()) return;
    streams.assign(known_streams_.begin(), known_streams_.end());
  }
  last_catalog_ = now;
  data_.send_img_catalog(streams);
}

void Engine::maybe_plot_tx_stats()
{
  if (!running_.load()) return;
  auto now = std::chrono::steady_clock::now();
  if (last_tx_stats_.time_since_epoch().count() != 0) {
    auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - last_tx_stats_);
    if (ms.count() < 1000) return;
  }
  last_tx_stats_ = now;
  const uint32_t ok = img_tx_ok_.exchange(0);
  const int level = tx_.level();
  // 约 1Hz：远程出图帧率与档位（Watch 可画曲线）。
  plot({{"img_tx_fps", static_cast<double>(ok)},
        {"img_tx_level", level}});
}

void Engine::var_loop()
{
  std::deque<VarEntry> pending;
  auto flush = [&]() {
    if (pending.empty()) return;
    const bool send_remote = cfg_.enable_remote && remote_ok_ && control_.has_head();
    std::vector<std::pair<uint64_t, std::string>> disk_rec;
    std::vector<std::string> remote_rec;
    if (cfg_.enable_local) disk_rec.reserve(pending.size());
    if (send_remote) remote_rec.reserve(pending.size());
    uint8_t prio = 1;
    for (auto & e : pending) {
      if (e.prio > prio) prio = e.prio;
      const bool emit_remote = send_remote && e.remote;
      if (emit_remote) {
        if (cfg_.enable_local) {
          disk_rec.emplace_back(e.ts, e.json_str);
        }
        remote_rec.push_back(std::move(e.json_str));
      } else if (cfg_.enable_local) {
        disk_rec.emplace_back(e.ts, std::move(e.json_str));
      }
    }
    pending.clear();
    // 落盘优先：弱网 UDP 失败不得拖住本地 .rlog。
    if (cfg_.enable_local && !disk_rec.empty()) {
      DiskJob job;
      job.prio = prio;
      job.urgent = (prio >= 3);
      job.jsons = std::move(disk_rec);
      enqueue_disk(std::move(job));
    }
    if (send_remote) {
      for (const auto & s : remote_rec) data_.send_raw_json(s);
    }
  };

  while (true) {
    {
      std::unique_lock<std::mutex> lock(var_mtx_);
      var_cv_.wait_for(lock, std::chrono::milliseconds(kVarWorkerPollMs),
                       [&] { return !var_buf_.empty() || !running_.load(); });
      if (!var_buf_.empty()) var_buf_.swap(pending);
      else if (!running_.load()) break;
    }
    flush();
  }
}

void Engine::img_loop()
{
  ImgFrame entry;
  while (true) {
    if (!mailbox_.take(entry, kImgWorkerPollMs, running_)) {
      if (!running_.load()) break;
      maybe_plot_tx_stats();
      continue;
    }
    const auto name = stream_name(entry.meta);
    const bool want_remote =
      cfg_.enable_remote && remote_ok_ && control_.has_head() &&
      control_.image_subscribed(name);
    if (!cfg_.enable_local && !want_remote) {
      entry.meta = nlohmann::json{};
      entry.img.release();
      continue;
    }

    // Host 上限与自适应档同步（subscribe / set_img_tx 可能刚更新）。
    tx_.set_host_cap(control_.host_tx_cap());
    const TxProfile txp = tx_.effective(cfg_.img_width, cfg_.img_quality);

    nlohmann::json meta = std::move(entry.meta);
    data_.inject(meta);
    if (!meta.contains("ts")) meta["ts"] = entry.ts;
    const cv::Mat mat = std::move(entry.img);

    const bool will_try_tx =
      want_remote && tx_fps_.select(entry.ts, name + "#tx", txp.fps);
    const bool same_as_local =
      txp.width == cfg_.img_width && txp.quality == cfg_.img_quality;

    std::vector<uint8_t> local_jpeg;
    bool have_local = false;
    if (cfg_.enable_local) {
      have_local = encode_jpeg(mat, cfg_.img_width, cfg_.img_quality, local_jpeg);
      if (have_local) {
        DiskJob job;
        job.image = true;
        job.prio = 0;
        job.ts = entry.ts;
        job.meta = meta.dump();
        if (will_try_tx && same_as_local) job.jpeg = local_jpeg;
        else job.jpeg = std::move(local_jpeg);
        enqueue_disk(std::move(job));
      }
    }

    if (will_try_tx) {
      std::vector<uint8_t> tx_jpeg;
      bool have_tx = false;
      if (have_local && same_as_local) {
        tx_jpeg = std::move(local_jpeg);
        have_tx = true;
      } else {
        have_tx = encode_jpeg(mat, txp.width, txp.quality, tx_jpeg);
      }
      if (have_tx) {
        nlohmann::json tx_meta = meta;
        tx_meta["img_tx_level"] = txp.level;
        tx_meta["img_tx_w"] = txp.width;
        tx_meta["img_tx_q"] = txp.quality;
        const bool ok =
          data_.try_send_image(tx_jpeg, entry.ts, tx_meta.dump());
        tx_.note_send(ok);
        if (ok) img_tx_ok_.fetch_add(1);
      }
    }
    maybe_plot_tx_stats();
    entry.meta = nlohmann::json{};
    entry.img.release();
  }
  mailbox_.clear();
}

void Engine::enqueue_disk(DiskJob job)
{
  if (!disk_open_.load() || disk_abort_.load()) return;
  {
    std::lock_guard<std::mutex> lock(disk_mtx_);
    if (!disk_open_.load() || disk_abort_.load()) return;
    while (disk_q_.size() >= kDiskQueueMax) {
      // 丢最低优先级；同级丢最旧。图像(0) < normal(1) < warn(2) < error(3)
      auto victim = disk_q_.begin();
      for (auto it = disk_q_.begin(); it != disk_q_.end(); ++it) {
        if (it->prio < victim->prio) victim = it;
        if (victim->prio == 0) break;
      }
      // 不允许低优先级新任务驱逐高优先级已入队任务。
      if (job.prio < victim->prio) return;
      disk_q_.erase(victim);
    }
    disk_q_.push_back(std::move(job));
  }
  disk_cv_.notify_one();
}

void Engine::disk_loop()
{
  auto last_sync = std::chrono::steady_clock::now();
  while (true) {
    DiskJob job;
    {
      std::unique_lock<std::mutex> lock(disk_mtx_);
      disk_cv_.wait_for(lock, std::chrono::milliseconds(kDiskSyncIntervalMs),
                        [&] { return !disk_q_.empty() || !disk_open_.load() || disk_abort_.load(); });
      if (disk_abort_.load()) {
        disk_idle_cv_.notify_all();
        break;
      }
      if (disk_q_.empty()) {
        disk_idle_cv_.notify_all();
        if (!disk_open_.load()) break;
        // 空闲也按周期 sync，避免长时间无写时残留页缓存。
        auto now = std::chrono::steady_clock::now();
        auto ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sync);
        if (ms.count() >= static_cast<int64_t>(kDiskSyncIntervalMs)) {
          lock.unlock();
          session_.sync(true);
          last_sync = now;
        }
        continue;
      }
      job = std::move(disk_q_.front());
      disk_q_.pop_front();
      if (disk_q_.empty()) disk_idle_cv_.notify_all();
    }
    if (job.image) session_.write_image(job.ts, job.meta, job.jpeg);
    else if (!job.jsons.empty()) session_.write_jsons(job.jsons);
    if (job.urgent) {
      session_.sync(true);
      last_sync = std::chrono::steady_clock::now();
    } else {
      auto now = std::chrono::steady_clock::now();
      auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_sync);
      if (ms.count() >= static_cast<int64_t>(kDiskSyncIntervalMs)) {
        session_.sync(true);
        last_sync = now;
      }
    }
  }
  session_.sync(true);
}

void Engine::ctrl_loop()
{
  control_.maybe_beacon();
  while (running_) {
    control_.poll();
    control_.check_head_timeout();
    control_.maybe_beacon();
    maybe_send_catalog();
    if (control_.has_head() && cfg_.heartbeat_interval_ms > 0) {
      auto now = std::chrono::steady_clock::now();
      if (last_hb_.time_since_epoch().count() == 0) {
        last_hb_ = now;
      } else {
        auto elapsed =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - last_hb_);
        if (elapsed.count() >= static_cast<int64_t>(cfg_.heartbeat_interval_ms)) {
          last_hb_ = now;
          data_.send_heartbeat();
        }
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(kCtrlWorkerPollMs));
  }
}

}  // namespace logger
}  // namespace omniscope
