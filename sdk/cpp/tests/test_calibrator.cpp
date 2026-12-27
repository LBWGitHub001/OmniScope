#include <cassert>
#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <vector>

#include <opencv2/opencv.hpp>
#include <yaml-cpp/yaml.h>

#include "omniscope/calibration/calibrator.hpp"

namespace
{
std::vector<cv::Point3f> make_board(int cols, int rows, float sq_mm)
{
  std::vector<cv::Point3f> pts;
  pts.reserve(cols * rows);
  for (int r = 0; r < rows; r++)
    for (int c = 0; c < cols; c++)
      pts.emplace_back(c * sq_mm, r * sq_mm, 0.f);
  return pts;
}

cv::Mat euler_rvec(double rx_deg, double ry_deg, double rz_deg)
{
  const double rx = rx_deg * CV_PI / 180.0;
  const double ry = ry_deg * CV_PI / 180.0;
  const double rz = rz_deg * CV_PI / 180.0;
  cv::Mat Rx = (cv::Mat_<double>(3, 3) << 1, 0, 0, 0, std::cos(rx), -std::sin(rx), 0, std::sin(rx), std::cos(rx));
  cv::Mat Ry = (cv::Mat_<double>(3, 3) << std::cos(ry), 0, std::sin(ry), 0, 1, 0, -std::sin(ry), 0, std::cos(ry));
  cv::Mat Rz = (cv::Mat_<double>(3, 3) << std::cos(rz), -std::sin(rz), 0, std::sin(rz), std::cos(rz), 0, 0, 0, 1);
  cv::Mat R = Rz * Ry * Rx;
  cv::Mat rvec;
  cv::Rodrigues(R, rvec);
  return rvec;
}

void generate_synthetic_views(
  calibration::Calibrator & calib, const cv::Mat & K, const cv::Mat & D,
  cv::Size img_sz, int n_views, double noise_sigma, bool fisheye = false)
{
  std::mt19937 rng(42);
  std::normal_distribution<float> noise(0.0f, static_cast<float>(noise_sigma));
  const auto obj = make_board(calib.pattern_size().width, calib.pattern_size().height,
                              static_cast<float>(calib.square_size_mm()));
  const float bw = (calib.pattern_size().width - 1) * static_cast<float>(calib.square_size_mm());
  const float bh = (calib.pattern_size().height - 1) * static_cast<float>(calib.square_size_mm());

  for (int i = 0; i < n_views; i++) {
    const double u = static_cast<double>(i) / std::max(1, n_views - 1);
    const double tx = (0.32 * std::sin(2.0 * CV_PI * 2.0 * u)) * 900.0 - bw * 0.5;
    const double ty = (0.28 * std::cos(2.0 * CV_PI * 3.0 * u)) * 700.0 - bh * 0.5;
    const double tz = 950.0 + 300.0 * std::sin(2.0 * CV_PI * 1.5 * u);
    cv::Mat rvec = euler_rvec(
      26.0 * std::sin(2.0 * CV_PI * 2.5 * u + 0.3),
      28.0 * std::cos(2.0 * CV_PI * 2.0 * u + 0.7),
      15.0 * std::sin(2.0 * CV_PI * 1.0 * u));
    cv::Mat tvec = (cv::Mat_<double>(3, 1) << tx, ty, tz);

    std::vector<cv::Point2f> proj;
    if (fisheye) {
      std::vector<cv::Point3d> obj_d;
      for (const auto & p : obj) obj_d.emplace_back(p.x, p.y, p.z);
      std::vector<cv::Point2d> pd;
      cv::fisheye::projectPoints(obj_d, pd, rvec, tvec, K, D);
      for (const auto & p : pd) proj.emplace_back(static_cast<float>(p.x), static_cast<float>(p.y));
    } else {
      cv::projectPoints(obj, rvec, tvec, K, D, proj);
    }
    if (noise_sigma > 0.0) {
      for (auto & p : proj) {
        p.x += noise(rng);
        p.y += noise(rng);
      }
    }
    const auto params = calib.sample_params(proj, img_sz);
    calib.add_sample(proj, params, img_sz, nullptr, /*ignore_novelty=*/true);
  }
}

void test_plumb_bob_and_speed()
{
  calibration::CalibratorConfig cfg;
  cfg.pattern_cols = 9;
  cfg.pattern_rows = 6;
  cfg.square_size_mm = 30.0;
  cfg.distortion_model = calibration::DistortionModel::PlumbBob;
  cfg.fix_k3 = false;
  cfg.min_samples = 20;

  calibration::Calibrator calib(cfg);
  const cv::Size sz(1280, 720);
  cv::Mat K_gt = (cv::Mat_<double>(3, 3) << 900.0, 0, 642.0, 0, 902.0, 358.0, 0, 0, 1.0);
  cv::Mat D_gt = (cv::Mat_<double>(1, 5) << -0.18, 0.09, 0.0005, -0.0004, -0.015);
  generate_synthetic_views(calib, K_gt, D_gt, sz, 42, 0.05);

  const auto prog = calib.progress();
  assert(prog.goodenough && "expected goodenough after 42 diverse views");

  auto t0 = std::chrono::steady_clock::now();
  const bool ok = calib.calibrate_camera();
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  assert(ok);

  const auto & cam = calib.camera();
  const double dfx_pct = std::abs(cam.camera_matrix.at<double>(0, 0) - 900.0) / 900.0 * 100.0;
  const double dfy_pct = std::abs(cam.camera_matrix.at<double>(1, 1) - 902.0) / 902.0 * 100.0;
  assert(dfx_pct < 0.2);
  assert(dfy_pct < 0.2);
  assert(cam.rms_error < 0.15);
  assert(cam.linear_error < 0.15);
  assert(ms < 1000.0);

  // YAML roundtrip check
  const std::string snip = calib.yaml_snippet();
  const std::string r2y = calib.ros2_yaml();
  auto y1 = YAML::Load(snip);
  auto y2 = YAML::Load(r2y);
  assert(y1["camera_matrix"] && y1["distort_coeffs"]);
  assert(y2["camera_matrix"] && y2["distortion_coefficients"]);

  std::cout << "[PASS] test_plumb_bob_and_speed: dfx=" << dfx_pct << "% rms="
            << cam.rms_error << "px lin=" << cam.linear_error << "px time=" << ms << "ms\n";
}

void test_outlier_rejection()
{
  calibration::CalibratorConfig cfg;
  cfg.pattern_cols = 9;
  cfg.pattern_rows = 6;
  cfg.square_size_mm = 30.0;
  cfg.enable_outlier_rejection = true;
  cfg.outlier_thresh_px = 0.5;
  cfg.min_samples = 20;

  calibration::Calibrator calib(cfg);
  const cv::Size sz(1280, 720);
  cv::Mat K_gt = (cv::Mat_<double>(3, 3) << 900.0, 0, 640.0, 0, 900.0, 360.0, 0, 0, 1.0);
  cv::Mat D_gt = (cv::Mat_<double>(1, 5) << -0.15, 0.05, 0.0, 0.0, 0.0);
  generate_synthetic_views(calib, K_gt, D_gt, sz, 28, 0.03);

  // Inject 2 severely corrupted views
  auto views = calib.sample_views();
  for (int bad_i : {0, 1}) {
    auto pts = views[bad_i].corners;
    pts[0].x += 12.0f;
    pts[10].y -= 10.0f;
    calib.add_sample(pts, calib.sample_params(pts, sz), sz, nullptr, /*ignore_novelty=*/true);
  }

  assert(calib.calibrate_camera());
  const auto & cam = calib.camera();
  assert(cam.outlier_indices.size() >= 2);
  assert(cam.rms_error < 0.15);
  std::cout << "[PASS] test_outlier_rejection: outliers=" << cam.outlier_indices.size()
            << " rms=" << cam.rms_error << "px\n";
}

void test_fisheye_and_undistort_maps()
{
  calibration::CalibratorConfig cfg;
  cfg.pattern_cols = 9;
  cfg.pattern_rows = 6;
  cfg.square_size_mm = 30.0;
  cfg.distortion_model = calibration::DistortionModel::Fisheye;
  cfg.min_samples = 15;

  calibration::Calibrator calib(cfg);
  const cv::Size sz(1280, 720);
  cv::Mat K_gt = (cv::Mat_<double>(3, 3) << 700.0, 0, 640.0, 0, 700.0, 360.0, 0, 0, 1.0);
  cv::Mat D_gt = (cv::Mat_<double>(4, 1) << -0.05, 0.01, -0.002, 0.0);
  generate_synthetic_views(calib, K_gt, D_gt, sz, 25, 0.05, /*fisheye=*/true);

  assert(calib.calibrate_camera());
  cv::Mat map1, map2;
  calib.init_undistort_maps(sz, map1, map2);
  assert(map1.size() == sz && map2.size() == sz);
  std::cout << "[PASS] test_fisheye_and_undistort_maps: rms=" << calib.camera().rms_error << "px\n";
}
}  // namespace

int main()
{
  test_plumb_bob_and_speed();
  test_outlier_rejection();
  test_fisheye_and_undistort_maps();
  std::cout << "All calibrator tests passed!\n";
  return 0;
}
