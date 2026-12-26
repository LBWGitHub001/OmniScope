#pragma once

#include <chrono>
#include <cmath>
#include <opencv2/imgproc.hpp>
#include <opencv2/opencv.hpp>
#include <vector>

#include "omniscope/calibration/calibrator.hpp"

namespace calibration
{

/// 生成像素中心对齐的棋盘格标定板纹理
/// 内角点 (0, 0) 精确位于 (margin + square_px - 0.5, margin + square_px - 0.5)
inline cv::Mat make_chessboard(cv::Size pattern, int square_px, int margin)
{
  const int cols = pattern.width + 1;
  const int rows = pattern.height + 1;
  cv::Mat board(
    rows * square_px + 2 * margin, cols * square_px + 2 * margin, CV_8UC3,
    cv::Scalar(255, 255, 255));
  for (int r = 0; r < rows; r++) {
    for (int c = 0; c < cols; c++) {
      if ((r + c) % 2 == 0) continue;
      cv::rectangle(
        board, {margin + c * square_px, margin + r * square_px},
        {margin + (c + 1) * square_px - 1, margin + (r + 1) * square_px - 1}, {0, 0, 0},
        cv::FILLED);
    }
  }
  return board;
}

/// 生成对称圆点标定板纹理；圆心 (j, i) 位于 (margin + j*spacing_px, margin + i*spacing_px)
inline cv::Mat make_circles_grid(
  cv::Size pattern, int spacing_px, int radius_px, int margin)
{
  const int w = (pattern.width - 1) * spacing_px + 2 * margin;
  const int h = (pattern.height - 1) * spacing_px + 2 * margin;
  cv::Mat board(h, w, CV_8UC3, cv::Scalar(255, 255, 255));
  for (int i = 0; i < pattern.height; i++) {
    for (int j = 0; j < pattern.width; j++) {
      cv::circle(
        board, {margin + j * spacing_px, margin + i * spacing_px}, radius_px, {0, 0, 0},
        cv::FILLED, cv::LINE_AA);
    }
  }
  return board;
}

/// 生成非对称圆点标定板纹理；圆心 (j, i) 位于 (margin + (2j + i%2)*spacing_px, margin + i*spacing_px)
inline cv::Mat make_acircles_grid(
  cv::Size pattern, int spacing_px, int radius_px, int margin)
{
  const int max_x = (2 * (pattern.width - 1) + 1) * spacing_px;
  const int max_y = (pattern.height - 1) * spacing_px;
  cv::Mat board(max_y + 2 * margin, max_x + 2 * margin, CV_8UC3, cv::Scalar(255, 255, 255));
  for (int i = 0; i < pattern.height; i++) {
    for (int j = 0; j < pattern.width; j++) {
      cv::circle(
        board, {margin + (2 * j + (i % 2)) * spacing_px, margin + i * spacing_px}, radius_px,
        {0, 0, 0}, cv::FILLED, cv::LINE_AA);
    }
  }
  return board;
}

/// 预计算像素到归一化相机光线 (rx, ry) 的精确逆畸变映射表
inline void build_camera_ray_map(
  cv::Size frame, const cv::Mat & K, const cv::Mat & D, DistortionModel model,
  cv::Mat & ray_x, cv::Mat & ray_y)
{
  const int total = frame.width * frame.height;
  std::vector<cv::Point2f> pixels;
  pixels.reserve(total);
  for (int v = 0; v < frame.height; v++) {
    for (int u = 0; u < frame.width; u++) {
      pixels.emplace_back(static_cast<float>(u), static_cast<float>(v));
    }
  }

  std::vector<cv::Point2f> rays;
  if (model == DistortionModel::Fisheye) {
    cv::fisheye::undistortPoints(pixels, rays, K, D);
  } else {
    cv::undistortPoints(pixels, rays, K, D);
  }

  ray_x.create(frame.height, frame.width, CV_32FC1);
  ray_y.create(frame.height, frame.width, CV_32FC1);
  for (int v = 0; v < frame.height; v++) {
    float * rx = ray_x.ptr<float>(v);
    float * ry = ray_y.ptr<float>(v);
    const int row_off = v * frame.width;
    for (int u = 0; u < frame.width; u++) {
      rx[u] = rays[row_off + u].x;
      ry[u] = rays[row_off + u].y;
    }
  }
}

/// 用预计算的精确逆光线图渲染 6-DOF 标定板图像（支持任意畸变模型）
inline cv::Mat render_board_from_rays(
  const cv::Mat & board_tex, double origin_x, double origin_y, double px_per_mm,
  const cv::Mat & ray_x, const cv::Mat & ray_y, const cv::Mat & rvec, const cv::Mat & tvec,
  const cv::Scalar & bg = cv::Scalar(32, 34, 40), double noise_stddev = 0.0,
  cv::RNG * rng = nullptr)
{
  cv::Mat R_cv;
  cv::Rodrigues(rvec, R_cv);
  R_cv.convertTo(R_cv, CV_64F);
  cv::Mat t_cv;
  tvec.convertTo(t_cv, CV_64F);
  t_cv = t_cv.reshape(1, 3);

  cv::Mat Rt = R_cv.t();
  cv::Mat C_m = -Rt * t_cv;  // 相机光心在标定板坐标系下坐标
  const double cx = C_m.at<double>(0);
  const double cy = C_m.at<double>(1);
  const double cz = C_m.at<double>(2);

  const double r00 = Rt.at<double>(0, 0), r01 = Rt.at<double>(0, 1), r02 = Rt.at<double>(0, 2);
  const double r10 = Rt.at<double>(1, 0), r11 = Rt.at<double>(1, 1), r12 = Rt.at<double>(1, 2);
  const double r20 = Rt.at<double>(2, 0), r21 = Rt.at<double>(2, 1), r22 = Rt.at<double>(2, 2);

  const int h = ray_x.rows;
  const int w = ray_x.cols;
  cv::Mat map_x(h, w, CV_32FC1, cv::Scalar(-1.0f));
  cv::Mat map_y(h, w, CV_32FC1, cv::Scalar(-1.0f));

  for (int v = 0; v < h; v++) {
    const float * rx = ray_x.ptr<float>(v);
    const float * ry = ray_y.ptr<float>(v);
    float * mx = map_x.ptr<float>(v);
    float * my = map_y.ptr<float>(v);
    for (int u = 0; u < w; u++) {
      const double x = rx[u];
      const double y = ry[u];
      const double dz = r20 * x + r21 * y + r22;
      if (std::abs(dz) < 1e-8) continue;
      const double s = -cz / dz;
      if (s <= 0.0) continue;
      const double dx = r00 * x + r01 * y + r02;
      const double dy = r10 * x + r11 * y + r12;
      const double xb = cx + s * dx;
      const double yb = cy + s * dy;
      mx[u] = static_cast<float>(origin_x + xb * px_per_mm);
      my[u] = static_cast<float>(origin_y + yb * px_per_mm);
    }
  }

  cv::Mat out;
  cv::remap(board_tex, out, map_x, map_y, cv::INTER_LINEAR, cv::BORDER_CONSTANT, bg);
  if (noise_stddev > 0.0) {
    cv::Mat noise(out.size(), CV_16SC3);
    if (rng)
      rng->fill(noise, cv::RNG::NORMAL, 0.0, noise_stddev);
    else
      cv::randn(noise, cv::Scalar::all(0), cv::Scalar::all(noise_stddev));
    cv::Mat out16;
    out.convertTo(out16, CV_16SC3);
    out16 += noise;
    out16.convertTo(out, CV_8UC3);
  }
  return out;
}

/// 物理精确的 3D 针孔 + 畸变仿真相机数据源，用于无硬件相机自测与精度基准
class TestFeed
{
public:
  explicit TestFeed(
    cv::Size pattern = {11, 8}, cv::Size frame = {640, 480},
    DistortionModel model = DistortionModel::PlumbBob, double square_size_mm = 40.0,
    const cv::Mat & custom_K = {}, const cv::Mat & custom_D = {})
  : pattern_(pattern),
    frame_(frame),
    model_(model),
    square_size_mm_(square_size_mm),
    t0_(std::chrono::steady_clock::now())
  {
    const int sq_px = 64;
    const int margin = 48;
    board_ = make_chessboard(pattern_, sq_px, margin);
    origin_x_ = static_cast<double>(margin + sq_px) - 0.5;
    origin_y_ = static_cast<double>(margin + sq_px) - 0.5;
    px_per_mm_ = static_cast<double>(sq_px) / square_size_mm_;

    if (!custom_K.empty()) {
      custom_K.convertTo(K_gt_, CV_64F);
    } else {
      const double fx = (model_ == DistortionModel::Fisheye ? 0.55 : 1.15) * frame_.width;
      const double fy = fx * 1.004;
      const double cx = 0.508 * frame_.width;
      const double cy = 0.492 * frame_.height;
      K_gt_ = cv::Mat(cv::Matx33d(fx, 0, cx, 0, fy, cy, 0, 0, 1));
    }

    if (!custom_D.empty()) {
      custom_D.convertTo(D_gt_, CV_64F);
      D_gt_ = D_gt_.reshape(1, 1).clone();
    } else if (model_ == DistortionModel::Fisheye) {
      D_gt_ = cv::Mat(cv::Matx<double, 1, 4>(-0.06, 0.015, -0.004, 0.001));
    } else if (model_ == DistortionModel::RationalPolynomial) {
      D_gt_ =
        cv::Mat(cv::Matx<double, 1, 8>(-0.32, 0.14, 0.0011, -0.0008, -0.025, 0.08, -0.04, 0.01));
    } else {
      D_gt_ = cv::Mat(cv::Matx<double, 1, 5>(-0.26, 0.095, 0.0011, -0.0009, -0.022));
    }

    build_camera_ray_map(frame_, K_gt_, D_gt_, model_, ray_x_, ray_y_);
  }

  /// 直接按指定 6-DOF 位姿渲染一张精确 3D 畸变标定图
  cv::Mat render_pose(
    const cv::Mat & rvec, const cv::Mat & tvec, double noise_stddev = 0.0,
    cv::RNG * rng = nullptr) const
  {
    return render_board_from_rays(
      board_, origin_x_, origin_y_, px_per_mm_, ray_x_, ray_y_, rvec, tvec,
      cv::Scalar(32, 34, 40), noise_stddev, rng);
  }

  void read(cv::Mat & img, std::chrono::steady_clock::time_point & timestamp)
  {
    timestamp = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(timestamp - t0_).count();

    const double board_w_mm = (pattern_.width - 1) * square_size_mm_;
    const double board_h_mm = (pattern_.height - 1) * square_size_mm_;

    // 平滑 6-DOF 轨迹：系统覆盖四象限、近远 Z 深度与 ±28° 倾角
    const double z_base = (model_ == DistortionModel::Fisheye) ? 580.0 : 1080.0;
    const double z = z_base + 260.0 * std::sin(t * 0.21);
    const double yaw = 0.45 * std::sin(t * 0.37);
    const double pitch = 0.42 * std::cos(t * 0.29);
    const double roll = 0.22 * std::sin(t * 0.17);

    const double fx = K_gt_.at<double>(0, 0);
    const double fy = K_gt_.at<double>(1, 1);
    const double half_w_world = (z * 0.27 * frame_.width) / fx;
    const double half_h_world = (z * 0.26 * frame_.height) / fy;
    const double tx =
      -0.5 * board_w_mm + half_w_world * std::sin(t * 0.33);
    const double ty =
      -0.5 * board_h_mm + half_h_world * std::cos(t * 0.26);

    const cv::Mat rvec(cv::Vec3d(pitch, yaw, roll));
    const cv::Mat tvec(cv::Vec3d(tx, ty, z));
    img = render_pose(rvec, tvec);

    cv::putText(
      img, "OMNISCOPE CALIBRATION TEST FEED", {12, 28}, cv::FONT_HERSHEY_SIMPLEX, 0.55,
      {0, 240, 255}, 2, cv::LINE_AA);
  }

  cv::Mat next_frame()
  {
    cv::Mat img;
    std::chrono::steady_clock::time_point ts;
    read(img, ts);
    return img;
  }

  const cv::Mat & ground_truth_K() const { return K_gt_; }
  const cv::Mat & ground_truth_D() const { return D_gt_; }
  DistortionModel distortion_model() const { return model_; }
  double square_size_mm() const { return square_size_mm_; }
  cv::Size frame_size() const { return frame_; }

private:
  cv::Size pattern_;
  cv::Size frame_;
  DistortionModel model_;
  double square_size_mm_;
  cv::Mat board_;
  double origin_x_ = 0.0;
  double origin_y_ = 0.0;
  double px_per_mm_ = 1.0;
  cv::Mat K_gt_;
  cv::Mat D_gt_;
  cv::Mat ray_x_;
  cv::Mat ray_y_;
  std::chrono::steady_clock::time_point t0_;
};

}  // namespace calibration
