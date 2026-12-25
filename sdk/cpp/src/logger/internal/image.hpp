#ifndef OMNISCOPE_LOGGER_INTERNAL_IMAGE_HPP
#define OMNISCOPE_LOGGER_INTERNAL_IMAGE_HPP

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <opencv2/core.hpp>
#include <string>
#include <unordered_map>
#include <vector>

namespace omniscope
{
namespace logger
{

struct ImgFrame
{
  uint64_t ts{0};
  nlohmann::json meta;
  cv::Mat img;
};

std::string stream_name(const nlohmann::json & meta);

// 按 stream name 相位锁帧率，未入选无拷贝；支持运行时 fps 与时钟回拨恢复。
class FpsGate
{
public:
  void reset();
  bool select(uint64_t ts, const std::string & name);
  // fps <= 0 时按 1fps 处理
  bool select(uint64_t ts, const std::string & name, int fps);

private:
  struct State
  {
    uint64_t last_ts{0};
    uint64_t due{0};
  };
  std::mutex mtx_;
  std::unordered_map<std::string, State> states_;
};

// 每路深度为 1 的图像邮箱（有序 map 保证轮询公平）。
class Mailbox
{
public:
  void reset();
  void publish(uint64_t ts, nlohmann::json meta, const cv::Mat & img);
  bool take(ImgFrame & out, int timeout_ms, const std::atomic<bool> & running);
  void wake();
  void clear();

private:
  struct Slot
  {
    ImgFrame entry;
    bool has{false};
  };
  std::map<std::string, Slot> slots_;
  std::string rr_key_;
  std::mutex mtx_;
  std::condition_variable cv_;
};

bool encode_jpeg(const cv::Mat & img, int width, int quality, std::vector<uint8_t> & jpeg);

}  // namespace logger
}  // namespace omniscope

#endif  // OMNISCOPE_LOGGER_INTERNAL_IMAGE_HPP
