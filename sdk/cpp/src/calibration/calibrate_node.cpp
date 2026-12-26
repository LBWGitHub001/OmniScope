#include <atomic>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <opencv2/opencv.hpp>

#include "omniscope/calibration/calibrator.hpp"
#include "omniscope/calibration/test_feed.hpp"
#include "omniscope/remote_logger.hpp"

using namespace std::chrono_literals;

namespace
{
static std::atomic<bool> g_exit{false};
static void sig_handler(int) { g_exit = true; }
constexpr auto kAutoAddGap = std::chrono::milliseconds(250);
constexpr auto kUiGap = std::chrono::milliseconds(66);  // ~15fps
constexpr int kPreviewW = 640;
constexpr double kMotionStablePx = 3.5;

std::string to_lower(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return s;
}

bool is_image_ext(const std::filesystem::path & p)
{
  const auto ext = to_lower(p.extension().string());
  return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tiff" ||
         ext == ".tif";
}

bool parse_size_arg(const std::string & s, int & cols, int & rows)
{
  const auto pos = s.find_first_of("xX");
  if (pos == std::string::npos) return false;
  try {
    cols = std::stoi(s.substr(0, pos));
    rows = std::stoi(s.substr(pos + 1));
    return cols >= 2 && rows >= 2;
  } catch (const std::exception &) {
    return false;
  }
}

std::string default_ros2_path_for(const std::string & result_path)
{
  namespace fs = std::filesystem;
  const fs::path p(result_path);
  if (p.has_parent_path()) return (p.parent_path() / "ost.yaml").string();
  return "ost.yaml";
}

void draw_pattern_overlay(
  cv::Mat & dst, const std::vector<cv::Point2f> & corners, const calibration::Calibrator & calib,
  double scale)
{
  std::vector<cv::Point2f> scaled = corners;
  if (scale != 1.0) {
    for (auto & c : scaled) {
      c.x = static_cast<float>(c.x * scale);
      c.y = static_cast<float>(c.y * scale);
    }
  }
  cv::drawChessboardCorners(dst, calib.pattern_size(), scaled, true);
}

void draw_straight_grid(cv::Mat & img)
{
  const cv::Scalar col(70, 210, 120);
  const int step_x = std::max(40, img.cols / 8);
  const int step_y = std::max(40, img.rows / 6);
  for (int x = step_x; x < img.cols; x += step_x) {
    cv::line(img, {x, 0}, {x, img.rows - 1}, col, 1, cv::LINE_AA);
  }
  for (int y = step_y; y < img.rows; y += step_y) {
    cv::line(img, {0, y}, {img.cols - 1, y}, col, 1, cv::LINE_AA);
  }
}

struct UndistortCache
{
  cv::Size size;
  std::string calibrated_at;
  calibration::DistortionModel model = calibration::DistortionModel::PlumbBob;
  cv::Mat map1, map2;

  void ensure(const calibration::Calibrator & calib, cv::Size sz)
  {
    if (!calib.has_camera()) {
      map1.release();
      map2.release();
      return;
    }
    const bool stale =
      map1.empty() || size != sz || calibrated_at != calib.calibrated_at() ||
      model != calib.camera().distortion_model;
    if (!stale) return;
    calib.init_undistort_maps(sz, map1, map2);
    size = sz;
    calibrated_at = calib.calibrated_at();
    model = calib.camera().distortion_model;
  }
};

cv::Mat make_preview(
  const cv::Mat & img, const std::vector<cv::Point2f> & live_corners, bool found,
  const calibration::Calibrator & calib, bool undistort, bool flash, UndistortCache & cache)
{
  if (img.empty()) return {};
  const double scale = (img.cols > kPreviewW) ? static_cast<double>(kPreviewW) / img.cols : 1.0;
  cv::Mat small;
  if (scale != 1.0)
    cv::resize(img, small, {}, scale, scale, cv::INTER_AREA);
  else
    small = img.clone();

  if (undistort && calib.has_camera()) {
    cache.ensure(calib, small.size());
    if (!cache.map1.empty() && !cache.map2.empty()) {
      cv::Mat und;
      cv::remap(small, und, cache.map1, cache.map2, cv::INTER_LINEAR);
      small = und;
      draw_straight_grid(small);
      cv::putText(
        small, "UNDISTORTED", {10, 22}, cv::FONT_HERSHEY_SIMPLEX, 0.55, {80, 235, 140}, 2,
        cv::LINE_AA);
    }
  } else {
    for (const auto & s : calib.sample_views()) {
      cv::circle(
        small,
        {static_cast<int>(s.params.mean_x * small.cols),
         static_cast<int>(s.params.mean_y * small.rows)},
        3, {40, 160, 220}, -1, cv::LINE_AA);
    }
    if (found && !live_corners.empty()) {
      draw_pattern_overlay(small, live_corners, calib, scale);
    }
  }

  if (flash) cv::rectangle(small, cv::Rect(0, 0, small.cols, small.rows), {0, 220, 0}, 4);
  return small;
}

nlohmann::json status_json(
  const calibration::Progress & prog, const calibration::Calibrator & calib, bool board,
  bool undistort, const std::string & hint, double exposure_us, bool saved,
  const std::string & ros2_path, bool calib_done = false)
{
  const auto & cfg = calib.config();
  nlohmann::json j;
  j["calib"] = true;
  j["calib_done"] = calib_done ? 1 : 0;
  j["board"] = board ? 1 : 0;
  j["n"] = prog.n;
  j["min_n"] = cfg.min_samples;
  j["x"] = prog.x;
  j["y"] = prog.y;
  j["size"] = prog.size;
  j["skew"] = prog.skew;
  j["goodenough"] = prog.goodenough ? 1 : 0;
  j["quadrants"] = {
    prog.quadrant_counts[0], prog.quadrant_counts[1], prog.quadrant_counts[2],
    prog.quadrant_counts[3]};
  j["hint"] = hint;
  j["undistort"] = undistort ? 1 : 0;
  j["has_cam"] = calib.has_camera() ? 1 : 0;
  j["saved"] = saved ? 1 : 0;
  j["exposure_us"] = exposure_us;
  j["distortion_model"] = calibration::distortion_model_name(cfg.distortion_model);
  j["pattern_type"] = calibration::pattern_type_name(cfg.pattern_type);
  j["pattern_cols"] = cfg.pattern_cols;
  j["pattern_rows"] = cfg.pattern_rows;
  j["square_size_mm"] = cfg.square_size_mm;
  j["release_object"] = cfg.use_release_object ? 1 : 0;
  j["fix_k3"] = cfg.fix_k3 ? 1 : 0;
  j["result_path"] = calib.result_path();
  j["ros2_path"] = ros2_path;

  if (!calib.calibrated_at().empty()) j["calibrated_at"] = calib.calibrated_at();
  if (calib.has_camera()) {
    const auto & cam = calib.camera();
    j["reproj"] = cam.reproj_error;
    j["rms_error"] = cam.rms_error;
    j["mean_error"] = cam.mean_error;
    j["max_error"] = cam.max_error;
    j["linear_error"] = cam.linear_error;
    j["inlier_count"] = static_cast<int>(cam.inlier_indices.size());
    j["outlier_count"] = static_cast<int>(cam.outlier_indices.size());
    j["outlier_indices"] = cam.outlier_indices;
    j["per_view_errors"] = cam.per_view_errors;
    j["std_dev_intrinsics"] = cam.std_dev_intrinsics;
    j["camera_matrix"] = std::vector<double>(
      cam.camera_matrix.begin<double>(), cam.camera_matrix.end<double>());
    j["distort_coeffs"] = std::vector<double>(
      cam.distort_coeffs.begin<double>(), cam.distort_coeffs.end<double>());
    if (!cam.projection_matrix.empty()) {
      j["projection_matrix"] = std::vector<double>(
        cam.projection_matrix.begin<double>(), cam.projection_matrix.end<double>());
    }
  } else {
    j["reproj"] = -1.0;
    j["rms_error"] = -1.0;
    j["mean_error"] = -1.0;
    j["max_error"] = -1.0;
    j["linear_error"] = -1.0;
    j["inlier_count"] = 0;
    j["outlier_count"] = 0;
    j["outlier_indices"] = nlohmann::json::array();
    j["per_view_errors"] = nlohmann::json::array();
    j["std_dev_intrinsics"] = nlohmann::json::array();
  }

  nlohmann::json samples = nlohmann::json::array();
  const auto views = calib.sample_views();
  const auto & pve = calib.camera().per_view_errors;
  for (size_t i = 0; i < views.size(); i++) {
    const auto & s = views[i];
    nlohmann::json entry = {
      {"x", s.params.mean_x},
      {"y", s.params.mean_y},
      {"nx", s.params.x},
      {"ny", s.params.y},
      {"size", s.params.size},
      {"skew", s.params.skew},
      {"sharpness", s.params.sharpness}};
    if (i < pve.size()) entry["err"] = pve[i];
    samples.push_back(std::move(entry));
  }
  j["samples"] = std::move(samples);
  return j;
}

double mean_corner_shift(
  const std::vector<cv::Point2f> & a, const std::vector<cv::Point2f> & b)
{
  if (a.empty() || a.size() != b.size()) return 1e9;
  double sum = 0.0;
  for (size_t i = 0; i < a.size(); i++) sum += cv::norm(a[i] - b[i]);
  return sum / static_cast<double>(a.size());
}

void print_camera_report(
  const calibration::Calibrator & calib, const std::string & ros2_path)
{
  const auto & cam = calib.camera();
  std::cout << "\n=== OmniScope Calibration Report ===\n";
  std::cout << fmt::format(
    "Pattern       : {} {}x{} ({:.2f} mm)\n",
    calibration::pattern_type_name(calib.config().pattern_type),
    calib.pattern_size().width, calib.pattern_size().height, calib.square_size_mm());
  std::cout << fmt::format(
    "Image Size    : {}x{}\n", cam.image_size.width, cam.image_size.height);
  std::cout << fmt::format(
    "Model         : {}{}\n",
    calibration::distortion_model_name(cam.distortion_model),
    calib.config().use_release_object ? " (release-object)" : "");
  std::cout << fmt::format(
    "Samples       : {} total / {} inliers / {} outliers\n",
    calib.size(), cam.inlier_indices.size(), cam.outlier_indices.size());
  std::cout << fmt::format("RMS Error     : {:.5f} px\n", cam.rms_error);
  std::cout << fmt::format("Mean Error    : {:.5f} px\n", cam.mean_error);
  std::cout << fmt::format("Max Error     : {:.5f} px\n", cam.max_error);
  std::cout << fmt::format("Linear Error  : {:.5f} px\n", cam.linear_error);
  std::cout << "K:\n" << cam.camera_matrix << "\n";
  std::cout << "D:\n" << cam.distort_coeffs << "\n";
  std::cout << "P:\n" << cam.projection_matrix << "\n";
  if (!cam.std_dev_intrinsics.empty()) {
    std::cout << "std_dev_intrinsics: [";
    for (size_t i = 0; i < cam.std_dev_intrinsics.size(); i++) {
      if (i) std::cout << ", ";
      std::cout << fmt::format("{:.5g}", cam.std_dev_intrinsics[i]);
    }
    std::cout << "]\n";
  }
  if (!cam.outlier_indices.empty()) {
    std::cout << "outlier_indices: [";
    for (size_t i = 0; i < cam.outlier_indices.size(); i++) {
      if (i) std::cout << ", ";
      std::cout << cam.outlier_indices[i];
    }
    std::cout << "]\n";
  }
  std::cout << "Saved result  : " << calib.result_path() << "\n";
  std::cout << "Saved ROS2    : " << ros2_path << "\n";
  std::cout << "====================================\n";
}

int run_offline_images(
  const std::string & images_dir, calibration::Calibrator & calib, const std::string & ros2_path)
{
  namespace fs = std::filesystem;
  if (!fs::exists(images_dir) || !fs::is_directory(images_dir)) {
    std::cerr << "[OmniScope Calibrate] Invalid --images directory: " << images_dir << std::endl;
    return 1;
  }

  std::vector<fs::path> files;
  for (const auto & entry : fs::directory_iterator(images_dir)) {
    if (entry.is_regular_file() && is_image_ext(entry.path())) files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());

  if (files.empty()) {
    std::cerr << "[OmniScope Calibrate] No image files found in: " << images_dir << std::endl;
    return 1;
  }

  int detected = 0;
  for (const auto & f : files) {
    cv::Mat img = cv::imread(f.string(), cv::IMREAD_COLOR);
    if (img.empty()) {
      std::cerr << "[WARN] Failed to read " << f.filename().string() << std::endl;
      continue;
    }
    std::vector<cv::Point2f> corners;
    calibration::SampleParams params;
    if (calib.detect(img, corners, params, /*refine=*/true)) {
      if (calib.add_sample(corners, params, img.size(), nullptr, /*ignore_novelty=*/true)) {
        detected++;
      }
    } else {
      std::cout << "[SKIP] No pattern in " << f.filename().string() << std::endl;
    }
  }

  std::cout << fmt::format(
    "[OmniScope Calibrate] Detected pattern in {}/{} images\n", detected, files.size());
  if (!calib.calibrate_camera()) {
    std::cerr << "[OmniScope Calibrate] Calibration failed (need >= "
              << calib.config().min_samples << " valid views)" << std::endl;
    return 1;
  }

  const bool saved_yaml = calib.save_yaml();
  const bool saved_ros2 = calib.save_ros2_yaml(ros2_path);
  print_camera_report(calib, ros2_path);
  if (!saved_yaml || !saved_ros2) {
    std::cerr << "[OmniScope Calibrate] Failed to save YAML outputs (result=" << saved_yaml
              << ", ros2=" << saved_ros2 << ")" << std::endl;
    return 1;
  }
  return 0;
}

void print_usage(const char * argv0)
{
  std::cout
    << "Usage: " << argv0 << " [options]\n"
    << "  --test                      Use synthetic 3D TestFeed\n"
    << "  --cam=N                     Camera index (default 0)\n"
    << "  --width=W --height=H        Camera capture resolution\n"
    << "  --name=STR                  Sender name (default omniscope_calib)\n"
    << "  --pattern=TYPE              chessboard | circles | acircles\n"
    << "  --size=COLSxROWS            Inner corner / grid size (e.g. 11x8)\n"
    << "  --square=MM                 Square / spacing size in mm\n"
    << "  --model=MODEL               plumb_bob | rational_polynomial | fisheye\n"
    << "  --fix-k3                    Fix radial k3 coefficient\n"
    << "  --fix-principal-point       Fix principal point (cx, cy)\n"
    << "  --fix-aspect-ratio          Fix fx == fy aspect ratio\n"
    << "  --zero-tangent-dist         Fix p1 = p2 = 0\n"
    << "  --release-object            Use cv::calibrateCameraRO\n"
    << "  --no-outlier-rejection      Disable two-pass MAD outlier rejection\n"
    << "  --min-samples=N             Minimum required views (default 20)\n"
    << "  --images=DIR                Offline batch calibration on image directory\n"
    << "  --output=PATH               Override result.yaml output path\n"
    << "  --ros2-output=PATH          Override ROS 2 ost.yaml output path\n";
}

}  // namespace

int main(int argc, char * argv[])
{
  bool use_test_feed = false;
  int cam_idx = 0;
  int req_w = 0;
  int req_h = 0;
  std::string sender_name = "omniscope_calib";
  std::string images_dir;
  std::string output_path;
  std::string ros2_output_path;

  calibration::Calibrator default_calib;
  calibration::CalibratorConfig calib_cfg = default_calib.config();

  for (int i = 1; i < argc; i++) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      return 0;
    } else if (arg == "--test") {
      use_test_feed = true;
    } else if (arg.rfind("--cam=", 0) == 0) {
      cam_idx = std::stoi(arg.substr(6));
    } else if (arg.rfind("--width=", 0) == 0) {
      req_w = std::stoi(arg.substr(8));
    } else if (arg.rfind("--height=", 0) == 0) {
      req_h = std::stoi(arg.substr(9));
    } else if (arg.rfind("--name=", 0) == 0) {
      sender_name = arg.substr(7);
    } else if (arg.rfind("--pattern=", 0) == 0) {
      calibration::PatternType pt;
      if (!calibration::parse_pattern_type(arg.substr(10), pt)) {
        std::cerr << "[OmniScope Calibrate] Invalid --pattern: " << arg.substr(10) << std::endl;
        return 1;
      }
      calib_cfg.pattern_type = pt;
    } else if (arg.rfind("--size=", 0) == 0) {
      int c = 0, r = 0;
      if (!parse_size_arg(arg.substr(7), c, r)) {
        std::cerr << "[OmniScope Calibrate] Invalid --size: " << arg.substr(7) << std::endl;
        return 1;
      }
      calib_cfg.pattern_cols = c;
      calib_cfg.pattern_rows = r;
    } else if (arg.rfind("--square=", 0) == 0) {
      calib_cfg.square_size_mm = std::stod(arg.substr(9));
    } else if (arg.rfind("--model=", 0) == 0) {
      calibration::DistortionModel dm;
      if (!calibration::parse_distortion_model(arg.substr(8), dm)) {
        std::cerr << "[OmniScope Calibrate] Invalid --model: " << arg.substr(8) << std::endl;
        return 1;
      }
      calib_cfg.distortion_model = dm;
    } else if (arg == "--fix-k3") {
      calib_cfg.fix_k3 = true;
    } else if (arg == "--fix-principal-point") {
      calib_cfg.fix_principal_point = true;
    } else if (arg == "--fix-aspect-ratio") {
      calib_cfg.fix_aspect_ratio = true;
    } else if (arg == "--zero-tangent-dist") {
      calib_cfg.zero_tangent_dist = true;
    } else if (arg == "--release-object") {
      calib_cfg.use_release_object = true;
    } else if (arg == "--no-outlier-rejection") {
      calib_cfg.enable_outlier_rejection = false;
    } else if (arg.rfind("--min-samples=", 0) == 0) {
      calib_cfg.min_samples = std::max(4, std::stoi(arg.substr(14)));
    } else if (arg.rfind("--images=", 0) == 0) {
      images_dir = arg.substr(9);
    } else if (arg.rfind("--output=", 0) == 0) {
      output_path = arg.substr(9);
    } else if (arg.rfind("--ros2-output=", 0) == 0) {
      ros2_output_path = arg.substr(14);
    } else {
      std::cerr << "[OmniScope Calibrate] Unknown option: " << arg << std::endl;
      return 1;
    }
  }

  calibration::Calibrator calib(calib_cfg);
  if (!output_path.empty())
    calib.set_result_path(output_path);
  else
    calib.set_result_path(default_calib.result_path());
  const std::string effective_ros2_path =
    ros2_output_path.empty() ? default_ros2_path_for(calib.result_path()) : ros2_output_path;

  // 离线批处理模式：无需网络与 RemoteLogger
  if (!images_dir.empty()) {
    return run_offline_images(images_dir, calib, effective_ros2_path);
  }

  omniscope::RemoteLogger::Config log_cfg;
  log_cfg.sender_name = sender_name;
  log_cfg.app = "calibrate";
  log_cfg.img_width = kPreviewW;
  omniscope::RemoteLogger::instance().init(log_cfg);

  std::unique_ptr<calibration::TestFeed> test_feed;
  std::unique_ptr<cv::VideoCapture> cap;

  if (use_test_feed) {
    std::cout << "[OmniScope Calibrate] Running with synthetic 3D TestFeed" << std::endl;
    const cv::Size feed_sz(req_w > 0 ? req_w : 640, req_h > 0 ? req_h : 480);
    test_feed = std::make_unique<calibration::TestFeed>(
      calib.pattern_size(), feed_sz, calib.config().distortion_model, calib.square_size_mm());
  } else {
    cap = std::make_unique<cv::VideoCapture>(cam_idx);
    if (!cap->isOpened()) {
      std::cerr << "[OmniScope Calibrate] Cannot open camera " << cam_idx
                << ", falling back to TestFeed" << std::endl;
      test_feed = std::make_unique<calibration::TestFeed>(
        calib.pattern_size(), cv::Size(640, 480), calib.config().distortion_model,
        calib.square_size_mm());
    } else {
      if (req_w > 0) cap->set(cv::CAP_PROP_FRAME_WIDTH, req_w);
      if (req_h > 0) cap->set(cv::CAP_PROP_FRAME_HEIGHT, req_h);
    }
  }

  std::signal(SIGINT, sig_handler);
  std::signal(SIGTERM, sig_handler);

  cv::Mat raw;
  std::vector<cv::Point2f> corners;
  std::vector<cv::Point2f> prev_corners;
  calibration::SampleParams params;
  UndistortCache undistort_cache;
  bool undistort = false;
  bool want_add = false;
  bool quit_cmd = false;
  bool saved = false;
  std::string hint = use_test_feed ? "Test feed active" : "Wave calibration board in view";
  double exposure_us = 6500.0;
  auto last_auto_add = std::chrono::steady_clock::now();
  auto flash_until = std::chrono::steady_clock::now();
  auto last_ui = std::chrono::steady_clock::now();

  std::cout << "[OmniScope Calibrate] Calibration service started (app=calibrate)" << std::endl;

  auto publish_status = [&](bool board, bool done = false) {
    const auto prog = calib.progress();
    omniscope::RemoteLogger::instance().plot(status_json(
      prog, calib, board, undistort, hint, exposure_us, saved, effective_ros2_path, done));
  };

  auto do_save = [&]() {
    if (!calib.has_camera()) {
      hint = "No calibration result to save";
      return false;
    }
    const bool ok_yaml = calib.save_yaml();
    const bool ok_ros2 = calib.save_ros2_yaml(effective_ros2_path);
    saved = ok_yaml && ok_ros2;
    if (saved) {
      hint = fmt::format("Saved {} & {}", calib.result_path(), effective_ros2_path);
      omniscope::RemoteLogger::instance().log("INFO", "{}", hint);
    } else {
      hint = fmt::format(
        "Save failed (result={}, ros2={})", ok_yaml ? "ok" : "err", ok_ros2 ? "ok" : "err");
      omniscope::RemoteLogger::instance().log("ERROR", "{}", hint);
    }
    return saved;
  };

  auto do_calibrate = [&](const nlohmann::json & msg) {
    auto cfg = calib.config();
    if (msg.contains("model") && msg["model"].is_string()) {
      calibration::DistortionModel dm;
      if (calibration::parse_distortion_model(msg["model"].get<std::string>(), dm))
        cfg.distortion_model = dm;
    }
    if (msg.contains("fix_k3") && msg["fix_k3"].is_boolean()) cfg.fix_k3 = msg["fix_k3"].get<bool>();
    if (msg.contains("release_object") && msg["release_object"].is_boolean())
      cfg.use_release_object = msg["release_object"].get<bool>();
    calib.set_config(cfg);

    const auto prog = calib.progress();
    if (prog.n < cfg.min_samples) {
      hint = fmt::format("Need >= {} samples", cfg.min_samples);
      publish_status(false);
      return;
    }

    hint = "Calibrating...";
    publish_status(false);

    if (!calib.calibrate_camera()) {
      hint = "Camera calib failed: check pose diversity / model";
      omniscope::RemoteLogger::instance().log("ERROR", "{}", hint);
      publish_status(false);
      return;
    }

    const std::string host_time = msg.value("host_time", "");
    if (!host_time.empty()) calib.set_calibrated_at(host_time);

    do_save();
    undistort = true;
    print_camera_report(calib, effective_ros2_path);
    publish_status(false);
  };

  auto apply_remote = [&](const nlohmann::json & msg) {
    const auto cmd = msg.value("cmd", "");
    if (cmd.empty()) return;

    if (cmd == "add") {
      want_add = true;
    } else if (cmd == "calibrate") {
      do_calibrate(msg);
    } else if (cmd == "drop") {
      calib.drop_last();
      saved = false;
      undistort = false;
      hint = "Dropped last sample";
    } else if (cmd == "drop_idx") {
      const int idx = msg.value("index", -1);
      if (calib.drop_sample(idx)) {
        saved = false;
        undistort = false;
        hint = fmt::format("Dropped sample #{}", idx);
      } else {
        hint = fmt::format("Invalid sample index {}", idx);
      }
    } else if (cmd == "drop_outliers") {
      const int removed = calib.drop_outliers();
      if (removed > 0) {
        saved = false;
        undistort = false;
        hint = fmt::format("Dropped {} outlier sample(s); re-calibrate", removed);
      } else {
        hint = "No flagged outliers to drop";
      }
    } else if (cmd == "reset") {
      calib.reset();
      saved = false;
      undistort = false;
      prev_corners.clear();
      hint = "Reset all samples";
    } else if (cmd == "save") {
      do_save();
    } else if (cmd == "undistort") {
      if (msg.contains("enable") && msg["enable"].is_boolean()) {
        undistort = msg["enable"].get<bool>() && calib.has_camera();
      } else {
        undistort = !undistort && calib.has_camera();
      }
      hint = undistort ? "Undistorted preview ON" : "Undistorted preview OFF";
    } else if (cmd == "set_model") {
      auto cfg = calib.config();
      if (msg.contains("model") && msg["model"].is_string()) {
        calibration::DistortionModel dm;
        if (calibration::parse_distortion_model(msg["model"].get<std::string>(), dm))
          cfg.distortion_model = dm;
      }
      if (msg.contains("fix_k3") && msg["fix_k3"].is_boolean())
        cfg.fix_k3 = msg["fix_k3"].get<bool>();
      if (msg.contains("release_object") && msg["release_object"].is_boolean())
        cfg.use_release_object = msg["release_object"].get<bool>();
      calib.set_config(cfg);
      saved = false;
      undistort = false;
      hint = fmt::format(
        "Model set: {}{}", calibration::distortion_model_name(cfg.distortion_model),
        cfg.use_release_object ? " (RO)" : "");
    } else if (cmd == "set_pattern") {
      auto cfg = calib.config();
      if (msg.contains("pattern") && msg["pattern"].is_string()) {
        calibration::PatternType pt;
        if (calibration::parse_pattern_type(msg["pattern"].get<std::string>(), pt))
          cfg.pattern_type = pt;
      }
      if (msg.contains("cols") && msg["cols"].is_number_integer())
        cfg.pattern_cols = std::max(2, msg["cols"].get<int>());
      if (msg.contains("rows") && msg["rows"].is_number_integer())
        cfg.pattern_rows = std::max(2, msg["rows"].get<int>());
      if (msg.contains("square_size_mm") && msg["square_size_mm"].is_number())
        cfg.square_size_mm = std::max(0.1, msg["square_size_mm"].get<double>());
      calib.set_config(cfg);
      saved = false;
      undistort = false;
      prev_corners.clear();
      hint = fmt::format(
        "Pattern set: {} {}x{} ({:.1f}mm)",
        calibration::pattern_type_name(cfg.pattern_type), cfg.pattern_cols, cfg.pattern_rows,
        cfg.square_size_mm);
    } else if (cmd == "set_exposure") {
      if (msg.contains("exposure_us")) {
        exposure_us = std::max(1.0, msg["exposure_us"].get<double>());
        if (cap && cap->isOpened()) {
          cap->set(cv::CAP_PROP_AUTO_EXPOSURE, 1.0);
          cap->set(cv::CAP_PROP_EXPOSURE, exposure_us * 1e-3);
        }
      }
      hint = fmt::format("Exposure updated: {:.0f} us", exposure_us);
    } else if (cmd == "quit" || cmd == "done") {
      hint = "Host closed session";
      publish_status(false, /*done=*/true);
      quit_cmd = true;
    }
  };

  while (!g_exit && !quit_cmd) {
    nlohmann::json remote;
    while (omniscope::RemoteLogger::instance().poll_json(remote)) {
      apply_remote(remote);
    }
    std::string legacy_cmd;
    while (omniscope::RemoteLogger::instance().poll_calib_cmd(legacy_cmd)) {
      apply_remote({{"cmd", legacy_cmd}});
    }
    if (quit_cmd) break;

    if (test_feed) {
      raw = test_feed->next_frame();
    } else if (cap) {
      cap->read(raw);
    }
    if (raw.empty()) {
      std::this_thread::sleep_for(10ms);
      continue;
    }

    const bool board = undistort ? false : calib.detect(raw, corners, params, false);

    // 帧间稳定性门控（自动采样防运动模糊；手动 add 跳过）
    bool stable = false;
    if (board) {
      if (!prev_corners.empty()) {
        stable = mean_corner_shift(corners, prev_corners) < kMotionStablePx;
      }
      prev_corners = corners;
    } else {
      prev_corners.clear();
    }

    const auto now = std::chrono::steady_clock::now();
    const bool cooled = (now - last_auto_add) >= kAutoAddGap;
    if (!undistort && board &&
        (want_add || (cooled && stable && calib.is_good_sample(params)))) {
      std::vector<cv::Point2f> refined;
      calibration::SampleParams refined_params;
      // 在全分辨率原始帧上执行高精度检测（SB 鞍点或自适应 cornerSubPix）
      if (calib.detect(raw, refined, refined_params, /*refine=*/true)) {
        if (calib.add_sample(
              refined, refined_params, raw.size(), nullptr, /*ignore_novelty=*/want_add)) {
          last_auto_add = now;
          flash_until = now + std::chrono::milliseconds(180);
          saved = false;
          hint = fmt::format("Added sample #{}", calib.size());
          omniscope::RemoteLogger::instance().log("INFO", "Sample {} added", calib.size());
        } else if (want_add) {
          hint = "Sample rejected";
        }
      } else if (want_add) {
        hint = "Full-res corner refinement failed";
      }
    }
    want_add = false;

    if (now - last_ui >= kUiGap) {
      last_ui = now;
      const bool flash = now < flash_until;
      publish_status(board);
      cv::Mat preview = make_preview(raw, corners, board, calib, undistort, flash, undistort_cache);
      if (!preview.empty()) {
        omniscope::RemoteLogger::instance().plot_image(preview, {{"name", "calibrate"}});
      }
    }

    std::this_thread::sleep_for(5ms);
  }

  omniscope::RemoteLogger::instance().shutdown();
  return 0;
}
