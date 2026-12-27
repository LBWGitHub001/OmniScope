#include "omniscope/calibration/calibrator.hpp"

#include <fmt/format.h>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <opencv2/core/eigen.hpp>
#include <sstream>

namespace calibration
{
namespace
{
constexpr double kNeedX = 0.70;
constexpr double kNeedY = 0.70;
constexpr double kNeedSize = 0.40;
constexpr double kNeedSkew = 0.50;

std::string to_lower(std::string s)
{
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return s;
}

double pdist(const cv::Point2f & a, const cv::Point2f & b)
{
  return cv::norm(a - b);
}

double cross2d(const cv::Point2f & a, const cv::Point2f & b)
{
  return static_cast<double>(a.x) * static_cast<double>(b.y) -
         static_cast<double>(a.y) * static_cast<double>(b.x);
}

void outside_corners(
  const std::vector<cv::Point2f> & corners, cv::Size pattern_size, cv::Point2f & up_left,
  cv::Point2f & up_right, cv::Point2f & down_right, cv::Point2f & down_left)
{
  const int w = pattern_size.width;
  up_left = corners.front();
  up_right = corners[w - 1];
  down_right = corners.back();
  down_left = corners[corners.size() - w];
}

double quad_area(
  const cv::Point2f & up_left, const cv::Point2f & up_right, const cv::Point2f & down_right,
  const cv::Point2f & down_left)
{
  // 两个三角形的海伦公式，与 ROS camera_calibration 一致
  auto heron = [](const cv::Point2f & a, const cv::Point2f & b, const cv::Point2f & c) {
    const double ab = pdist(a, b);
    const double bc = pdist(b, c);
    const double ca = pdist(c, a);
    const double s = 0.5 * (ab + bc + ca);
    const double v = s * (s - ab) * (s - bc) * (s - ca);
    return v > 0 ? std::sqrt(v) : 0.0;
  };
  return heron(up_left, up_right, down_right) + heron(up_left, down_left, down_right);
}

double corner_angle_from_right(
  const cv::Point2f & a, const cv::Point2f & b, const cv::Point2f & c)
{
  const cv::Point2f ab = a - b;
  const cv::Point2f cb = c - b;
  const double na = cv::norm(ab);
  const double nc = cv::norm(cb);
  if (na < 1e-6 || nc < 1e-6) return 0.0;
  const double cosv = std::clamp((ab.dot(cb)) / (na * nc), -1.0, 1.0);
  return std::abs(std::acos(cosv) - CV_PI / 2.0);
}

double median_value(std::vector<double> vals)
{
  if (vals.empty()) return 0.0;
  const size_t n = vals.size();
  std::nth_element(vals.begin(), vals.begin() + n / 2, vals.end());
  double med = vals[n / 2];
  if (n % 2 == 0) {
    auto it = std::max_element(vals.begin(), vals.begin() + n / 2);
    med = 0.5 * (med + *it);
  }
  return med;
}

cv::Mat ensure_row_double(const cv::Mat & m)
{
  if (m.empty()) return {};
  cv::Mat d;
  m.convertTo(d, CV_64F);
  return d.reshape(1, 1).clone();
}

std::string format_flow(const cv::Mat & m)
{
  std::ostringstream ss;
  ss << "[";
  cv::Mat d;
  if (m.type() == CV_64F && m.isContinuous())
    d = m;
  else
    m.convertTo(d, CV_64F);
  d = d.reshape(1, 1);
  const int n = d.cols;
  const double * p = d.ptr<double>();
  for (int i = 0; i < n; i++) {
    if (i) ss << ", ";
    ss << fmt::format("{:.16g}", p[i]);
  }
  ss << "]";
  return ss.str();
}

std::string format_flow_vec(const std::vector<double> & v)
{
  std::ostringstream ss;
  ss << "[";
  for (size_t i = 0; i < v.size(); i++) {
    if (i) ss << ", ";
    ss << fmt::format("{:.16g}", v[i]);
  }
  ss << "]";
  return ss.str();
}

double point_to_line_dist(
  const cv::Point2f & p, const cv::Point2f & a, const cv::Point2f & b)
{
  const cv::Point2f ab = b - a;
  const double len = cv::norm(ab);
  if (len < 1e-9) return 0.0;
  return std::abs(cross2d(ab, p - a)) / len;
}

}  // namespace

bool parse_pattern_type(const std::string & s, PatternType & out)
{
  const auto k = to_lower(s);
  if (k == "chessboard" || k == "chess" || k == "checkerboard") {
    out = PatternType::Chessboard;
    return true;
  }
  if (k == "circles" || k == "symmetric_circles" || k == "circles_grid") {
    out = PatternType::Circles;
    return true;
  }
  if (k == "acircles" || k == "asymmetric_circles" || k == "acircles_grid") {
    out = PatternType::AsymmetricCircles;
    return true;
  }
  return false;
}

bool parse_distortion_model(const std::string & s, DistortionModel & out)
{
  const auto k = to_lower(s);
  if (k == "plumb_bob" || k == "plumbbob" || k == "pinhole" || k == "radtan") {
    out = DistortionModel::PlumbBob;
    return true;
  }
  if (k == "rational_polynomial" || k == "rational") {
    out = DistortionModel::RationalPolynomial;
    return true;
  }
  if (k == "equidistant" || k == "fisheye") {
    out = DistortionModel::Fisheye;
    return true;
  }
  return false;
}

std::string Calibrator::now_local_string()
{
  using clock = std::chrono::system_clock;
  const auto t = clock::to_time_t(clock::now());
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &t);
#else
  localtime_r(&t, &tm);
#endif
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
  return buf;
}

std::string Calibrator::resolve_result_path()
{
  namespace fs = std::filesystem;
  const fs::path rel = kResultRel;
  auto try_dir = [&](const fs::path & root) -> std::string {
    const auto cand = root / rel;
    if (fs::exists(cand) || fs::exists(root / "calibration") || fs::exists(root / "CMakeLists.txt"))
      return cand.string();
    return {};
  };

  fs::path cur = fs::current_path();
  for (int i = 0; i < 6; i++) {
    auto hit = try_dir(cur);
    if (!hit.empty()) {
      fs::create_directories(fs::path(hit).parent_path());
      return hit;
    }
    if (!cur.has_parent_path() || cur == cur.parent_path()) break;
    cur = cur.parent_path();
  }
  fs::create_directories(rel.parent_path());
  return rel.string();
}

Calibrator::Calibrator()
: pattern_size_(config_.pattern_cols, config_.pattern_rows),
  square_size_mm_(config_.square_size_mm),
  R_gimbal2imubody_(config_.R_gimbal2imubody),
  result_path_(resolve_result_path())
{
  try {
    const auto y = YAML::LoadFile(result_path_);
    if (y["pattern_cols"]) config_.pattern_cols = y["pattern_cols"].as<int>();
    if (y["pattern_rows"]) config_.pattern_rows = y["pattern_rows"].as<int>();
    if (y["square_size_mm"]) config_.square_size_mm = y["square_size_mm"].as<double>();
    if (y["pattern_type"]) {
      PatternType pt;
      if (parse_pattern_type(y["pattern_type"].as<std::string>(), pt)) config_.pattern_type = pt;
    }
    if (y["distortion_model"]) {
      DistortionModel dm;
      if (parse_distortion_model(y["distortion_model"].as<std::string>(), dm))
        config_.distortion_model = dm;
    }
    if (y["fix_k3"]) config_.fix_k3 = y["fix_k3"].as<bool>();
    if (y["use_release_object"])
      config_.use_release_object = y["use_release_object"].as<bool>();
    if (y["camera_name"]) config_.camera_name = y["camera_name"].as<std::string>();
    if (y["R_gimbal2imubody"] && y["R_gimbal2imubody"].IsSequence() &&
        y["R_gimbal2imubody"].size() == 9) {
      auto v = y["R_gimbal2imubody"].as<std::vector<double>>();
      config_.R_gimbal2imubody =
        Eigen::Map<Eigen::Matrix<double, 3, 3, Eigen::RowMajor>>(v.data());
    }
  } catch (const std::exception &) {
    // 缺文件或字段时用默认值
  }
  pattern_size_ = {config_.pattern_cols, config_.pattern_rows};
  square_size_mm_ = config_.square_size_mm;
  R_gimbal2imubody_ = config_.R_gimbal2imubody;
}

Calibrator::Calibrator(
  int pattern_cols, int pattern_rows, double square_size_mm,
  const Eigen::Matrix3d & R_gimbal2imubody)
: pattern_size_(pattern_cols, pattern_rows),
  square_size_mm_(square_size_mm),
  R_gimbal2imubody_(R_gimbal2imubody),
  result_path_(resolve_result_path())
{
  config_.pattern_cols = pattern_cols;
  config_.pattern_rows = pattern_rows;
  config_.square_size_mm = square_size_mm;
  config_.R_gimbal2imubody = R_gimbal2imubody;
}

Calibrator::Calibrator(const CalibratorConfig & config)
: config_(config),
  pattern_size_(config.pattern_cols, config.pattern_rows),
  square_size_mm_(config.square_size_mm),
  R_gimbal2imubody_(config.R_gimbal2imubody),
  result_path_(resolve_result_path())
{
}

void Calibrator::set_config(const CalibratorConfig & cfg)
{
  const bool geom_changed =
    (cfg.pattern_type != config_.pattern_type) ||
    (cfg.pattern_cols != config_.pattern_cols) ||
    (cfg.pattern_rows != config_.pattern_rows) ||
    (std::abs(cfg.square_size_mm - config_.square_size_mm) > 1e-9);
  config_ = cfg;
  pattern_size_ = {config_.pattern_cols, config_.pattern_rows};
  square_size_mm_ = config_.square_size_mm;
  R_gimbal2imubody_ = config_.R_gimbal2imubody;
  if (geom_changed) samples_.clear();
  invalidate_results();
}

void Calibrator::invalidate_results()
{
  camera_ = {};
  handeye_ = {};
  calibrated_at_.clear();
}

double Calibrator::compute_sharpness(
  const cv::Mat & img, const std::vector<cv::Point2f> & corners) const
{
  if (img.empty() || corners.empty()) return 0.0;
  cv::Mat gray;
  if (img.channels() == 3)
    cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
  else if (img.channels() == 4)
    cv::cvtColor(img, gray, cv::COLOR_BGRA2GRAY);
  else
    gray = img;

  constexpr int kHalf = 7;
  double sum_var = 0.0;
  int count = 0;
  const int step = std::max(1, static_cast<int>(corners.size() / 24));
  for (size_t i = 0; i < corners.size(); i += step) {
    const int cx = static_cast<int>(std::round(corners[i].x));
    const int cy = static_cast<int>(std::round(corners[i].y));
    const cv::Rect roi =
      cv::Rect(cx - kHalf, cy - kHalf, 2 * kHalf + 1, 2 * kHalf + 1) &
      cv::Rect(0, 0, gray.cols, gray.rows);
    if (roi.width < 5 || roi.height < 5) continue;
    cv::Mat lap;
    cv::Laplacian(gray(roi), lap, CV_64F);
    cv::Scalar mean, stddev;
    cv::meanStdDev(lap, mean, stddev);
    sum_var += stddev[0] * stddev[0];
    count++;
  }
  return count > 0 ? sum_var / static_cast<double>(count) : 0.0;
}

bool Calibrator::canonicalize_and_validate(
  std::vector<cv::Point2f> & corners, cv::Size img_size) const
{
  const int w = pattern_size_.width;
  const int h = pattern_size_.height;
  if (w < 2 || h < 2 || corners.size() != static_cast<size_t>(w * h)) return false;

  const double m = config_.border_margin_px;
  for (const auto & c : corners) {
    if (!std::isfinite(c.x) || !std::isfinite(c.y)) return false;
    if (c.x < m || c.y < m || c.x > (img_size.width - 1.0 - m) ||
        c.y > (img_size.height - 1.0 - m))
      return false;
  }

  auto get_quad = [&](cv::Point2f & ul, cv::Point2f & ur, cv::Point2f & dr, cv::Point2f & dl) {
    outside_corners(corners, pattern_size_, ul, ur, dr, dl);
    return cross2d(ur - ul, dl - ul);
  };

  cv::Point2f ul, ur, dr, dl;
  double cross = get_quad(ul, ur, dr, dl);

  // 若 SB 检测偶发镜像/行翻转导致手性为负，翻转行序恢复右手正向
  // 对非对称圆点阵仅在奇行数时行翻转保形
  if (cross < 0.0 &&
      (config_.pattern_type != PatternType::AsymmetricCircles || (h % 2 == 1))) {
    for (int r = 0; r < h / 2; r++) {
      const int opp = h - 1 - r;
      for (int c = 0; c < w; c++) {
        std::swap(corners[r * w + c], corners[opp * w + c]);
      }
    }
    cross = get_quad(ul, ur, dr, dl);
  }

  // 若倒置 180°，整体反转以保持统一方向（仅棋盘格/对称圆点阵；非对称圆点阵由 OpenCV 确定）
  if (config_.pattern_type != PatternType::AsymmetricCircles) {
    const double dx = (ur.x - ul.x) + (dr.x - dl.x);
    if (dx < 0.0) {
      std::reverse(corners.begin(), corners.end());
      cross = get_quad(ul, ur, dr, dl);
    }
  }

  if (cross <= 0.0) return false;
  if (quad_area(ul, ur, dr, dl) <= 100.0) return false;

  // 严格凸性检查（4 条边连续叉积均 > 0）
  const cv::Point2f quad[4] = {ul, ur, dr, dl};
  for (int i = 0; i < 4; i++) {
    const cv::Point2f e1 = quad[(i + 1) % 4] - quad[i];
    const cv::Point2f e2 = quad[(i + 2) % 4] - quad[(i + 1) % 4];
    if (cross2d(e1, e2) <= 0.0) return false;
  }

  return true;
}

bool Calibrator::detect(
  const cv::Mat & img, std::vector<cv::Point2f> & corners, SampleParams & params,
  bool refine) const
{
  corners.clear();
  if (img.empty()) return false;

  cv::Mat gray;
  if (img.channels() == 3)
    cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
  else if (img.channels() == 4)
    cv::cvtColor(img, gray, cv::COLOR_BGRA2GRAY);
  else
    gray = img;

  bool found = false;
  bool used_sb = false;

  if (config_.pattern_type == PatternType::Chessboard) {
    if (!refine) {
      // 实时预览模式：大图适度缩放快检
      constexpr int kDetectMaxW = 1280;
      double scale = 1.0;
      cv::Mat detect_gray = gray;
      if (gray.cols > kDetectMaxW) {
        scale = static_cast<double>(kDetectMaxW) / gray.cols;
        cv::resize(gray, detect_gray, cv::Size(), scale, scale, cv::INTER_AREA);
      }

      const int flags_fast =
        cv::CALIB_CB_ADAPTIVE_THRESH | cv::CALIB_CB_NORMALIZE_IMAGE | cv::CALIB_CB_FAST_CHECK;
      found = cv::findChessboardCorners(detect_gray, pattern_size_, corners, flags_fast);
      if (!found && config_.use_sb_detector) {
        found = cv::findChessboardCornersSB(
          detect_gray, pattern_size_, corners, cv::CALIB_CB_NORMALIZE_IMAGE);
        used_sb = found;
      }
      if (!found) {
        found = cv::findChessboardCorners(
          detect_gray, pattern_size_, corners,
          cv::CALIB_CB_ADAPTIVE_THRESH | cv::CALIB_CB_NORMALIZE_IMAGE);
      }

      if (found && scale != 1.0) {
        const float inv = static_cast<float>(1.0 / scale);
        for (auto & c : corners) {
          c.x *= inv;
          c.y *= inv;
        }
      }
    } else {
      // 入库 / 离线高精度模式：优先快速经典检测 + 安全自适应 cornerSubPix，失败再回退 SB 鞍点检测
      const int flags_fast =
        cv::CALIB_CB_ADAPTIVE_THRESH | cv::CALIB_CB_NORMALIZE_IMAGE | cv::CALIB_CB_FAST_CHECK;
      const int flags_fq =
        cv::CALIB_CB_ADAPTIVE_THRESH | cv::CALIB_CB_NORMALIZE_IMAGE | cv::CALIB_CB_FILTER_QUADS;
      found = cv::findChessboardCorners(gray, pattern_size_, corners, flags_fast);
      if (!found) {
        found = cv::findChessboardCorners(gray, pattern_size_, corners, flags_fq);
      }
      if (!found) {
        found = cv::findChessboardCorners(
          gray, pattern_size_, corners,
          cv::CALIB_CB_ADAPTIVE_THRESH | cv::CALIB_CB_NORMALIZE_IMAGE);
      }
      if (found) {
        refine_corners(gray, corners);
      } else if (config_.use_sb_detector) {
        // 经典检测失败时回退 SB 鞍点检测（不再重复执行 cornerSubPix 以免退化精度）
        found = cv::findChessboardCornersSB(
          gray, pattern_size_, corners, cv::CALIB_CB_NORMALIZE_IMAGE | cv::CALIB_CB_ACCURACY);
        if (!found) {
          found = cv::findChessboardCornersSB(
            gray, pattern_size_, corners,
            cv::CALIB_CB_NORMALIZE_IMAGE | cv::CALIB_CB_EXHAUSTIVE | cv::CALIB_CB_ACCURACY);
        }
        if (found) used_sb = true;
      }
    }
  } else {
    const int base_flag = (config_.pattern_type == PatternType::AsymmetricCircles)
                            ? cv::CALIB_CB_ASYMMETRIC_GRID
                            : cv::CALIB_CB_SYMMETRIC_GRID;
    found = cv::findCirclesGrid(
      gray, pattern_size_, corners, base_flag | cv::CALIB_CB_CLUSTERING);
    if (!found) {
      found = cv::findCirclesGrid(gray, pattern_size_, corners, base_flag);
    }
  }

  (void)used_sb;
  if (!found) {
    corners.clear();
    return false;
  }

  if (!canonicalize_and_validate(corners, img.size())) {
    corners.clear();
    return false;
  }

  params = compute_params(corners, img.size(), pattern_size_);
  params.sharpness = compute_sharpness(gray, corners);
  if (refine && config_.min_sharpness > 0.0 && params.sharpness < config_.min_sharpness) {
    corners.clear();
    return false;
  }
  return true;
}

void Calibrator::refine_corners(const cv::Mat & img, std::vector<cv::Point2f> & corners) const
{
  if (corners.empty() || img.empty()) return;
  cv::Mat gray;
  if (img.channels() == 3)
    cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
  else if (img.channels() == 4)
    cv::cvtColor(img, gray, cv::COLOR_BGRA2GRAY);
  else
    gray = img;

  // ROS 2 自适应搜索窗口：根据相邻角点最小间距计算半窗半径
  double min_dist = 1e9;
  const int w = pattern_size_.width;
  const int h = pattern_size_.height;
  if (w >= 2 && h >= 2 && corners.size() == static_cast<size_t>(w * h)) {
    for (int r = 0; r < h; r++) {
      for (int c = 0; c < w; c++) {
        const size_t idx = static_cast<size_t>(r * w + c);
        if (c + 1 < w) min_dist = std::min(min_dist, pdist(corners[idx], corners[idx + 1]));
        if (r + 1 < h) min_dist = std::min(min_dist, pdist(corners[idx], corners[idx + w]));
      }
    }
  }
  int r = 5;
  if (min_dist < 1e8 && min_dist > 1.0) {
    // 较 ROS 2 的 ceil(0.5*min_dist) 更安全：避免大棋盘格边缘角点被误拉偏
    r = std::clamp(static_cast<int>(std::round(min_dist * 0.28)), 3, 11);
    r = std::min(r, std::max(2, static_cast<int>(std::floor(min_dist * 0.40))));
  }

  cv::cornerSubPix(
    gray, corners, cv::Size(r, r), cv::Size(-1, -1),
    cv::TermCriteria(cv::TermCriteria::EPS + cv::TermCriteria::COUNT, 100, 1e-4));
}

SampleParams Calibrator::sample_params(
  const std::vector<cv::Point2f> & corners, cv::Size img_size) const
{
  return compute_params(corners, img_size, pattern_size_);
}

bool Calibrator::is_good_sample(const SampleParams & params) const
{
  if (samples_.empty()) return true;
  double best = 1e9;
  for (const auto & s : samples_) best = std::min(best, param_l1(params, s.params));
  return best > config_.min_param_dist;
}

bool Calibrator::add_sample(
  const std::vector<cv::Point2f> & corners, const SampleParams & params, cv::Size img_size,
  const Eigen::Quaterniond * q, bool ignore_novelty)
{
  if (corners.size() != static_cast<size_t>(pattern_size_.width * pattern_size_.height))
    return false;
  if (!ignore_novelty && !is_good_sample(params)) return false;

  img_size_ = img_size;
  Sample s;
  s.corners = corners;
  s.params = params;
  if (q) {
    s.q = *q;
    s.has_q = true;
  }
  samples_.push_back(std::move(s));
  invalidate_results();
  return true;
}

void Calibrator::drop_last()
{
  if (samples_.empty()) return;
  samples_.pop_back();
  invalidate_results();
}

bool Calibrator::drop_sample(int index)
{
  if (index < 0 || index >= static_cast<int>(samples_.size())) return false;
  samples_.erase(samples_.begin() + index);
  invalidate_results();
  return true;
}

int Calibrator::drop_outliers()
{
  if (!has_camera() || camera_.outlier_indices.empty()) return 0;
  std::vector<int> idx = camera_.outlier_indices;
  std::sort(idx.begin(), idx.end(), std::greater<int>());
  int removed = 0;
  for (int i : idx) {
    if (i >= 0 && i < static_cast<int>(samples_.size())) {
      samples_.erase(samples_.begin() + i);
      removed++;
    }
  }
  if (removed > 0) invalidate_results();
  return removed;
}

void Calibrator::reset()
{
  samples_.clear();
  invalidate_results();
}

std::vector<Calibrator::SampleView> Calibrator::sample_views() const
{
  std::vector<SampleView> out;
  out.reserve(samples_.size());
  for (const auto & s : samples_) out.push_back({s.corners, s.params, s.has_q});
  return out;
}

Progress Calibrator::progress() const
{
  Progress p;
  p.n = static_cast<int>(samples_.size());
  for (const auto & s : samples_) {
    if (s.has_q) p.n_with_q++;
    const bool right = s.params.mean_x >= 0.5;
    const bool bottom = s.params.mean_y >= 0.5;
    if (!bottom && !right) p.quadrant_counts[0]++;       // Q2 top-left
    else if (!bottom && right) p.quadrant_counts[1]++;   // Q1 top-right
    else if (bottom && !right) p.quadrant_counts[2]++;   // Q3 bottom-left
    else p.quadrant_counts[3]++;                         // Q4 bottom-right
  }
  if (samples_.empty()) return p;

  double min_x = 1e9, max_x = -1e9, min_y = 1e9, max_y = -1e9;
  double min_s = 1e9, max_s = -1e9, max_sk = 0;
  (void)min_s;
  for (const auto & s : samples_) {
    min_x = std::min(min_x, s.params.x);
    max_x = std::max(max_x, s.params.x);
    min_y = std::min(min_y, s.params.y);
    max_y = std::max(max_y, s.params.y);
    min_s = std::min(min_s, s.params.size);
    max_s = std::max(max_s, s.params.size);
    max_sk = std::max(max_sk, s.params.skew);
  }
  p.x = std::min(1.0, (max_x - min_x) / kNeedX);
  p.y = std::min(1.0, (max_y - min_y) / kNeedY);
  // 与 ROS 2 camera_calibration 一致：不奖励小尺寸（min_size=0）
  p.size = std::min(1.0, max_s / kNeedSize);
  p.skew = std::min(1.0, max_sk / kNeedSkew);

  const bool all_quads = p.quadrant_counts[0] >= 1 && p.quadrant_counts[1] >= 1 &&
                         p.quadrant_counts[2] >= 1 && p.quadrant_counts[3] >= 1;
  const bool full_coverage =
    p.x >= 1.0 && p.y >= 1.0 && p.size >= 1.0 && p.skew >= 1.0 && all_quads;
  // 与 ROS 2 一致：>= 40 帧且覆盖四象限即可触发 goodenough
  const bool enough_diverse = (p.n >= 40) && all_quads;
  p.goodenough = (p.n >= config_.min_samples) && (full_coverage || enough_diverse);
  return p;
}

std::vector<cv::Point3f> Calibrator::object_points() const
{
  std::vector<cv::Point3f> pts;
  pts.reserve(pattern_size_.width * pattern_size_.height);
  const float sq = static_cast<float>(square_size_mm_);
  if (config_.pattern_type == PatternType::AsymmetricCircles) {
    for (int i = 0; i < pattern_size_.height; i++) {
      for (int j = 0; j < pattern_size_.width; j++) {
        pts.emplace_back(static_cast<float>(2 * j + (i % 2)) * sq, static_cast<float>(i) * sq, 0.0f);
      }
    }
  } else {
    for (int i = 0; i < pattern_size_.height; i++) {
      for (int j = 0; j < pattern_size_.width; j++) {
        pts.emplace_back(static_cast<float>(j) * sq, static_cast<float>(i) * sq, 0.0f);
      }
    }
  }
  return pts;
}

SampleParams Calibrator::compute_params(
  const std::vector<cv::Point2f> & corners, cv::Size img_size, cv::Size pattern_size)
{
  SampleParams p;
  if (corners.empty() || img_size.width <= 0 || img_size.height <= 0) return p;

  double x_min = 1e9, x_max = -1e9, y_min = 1e9, y_max = -1e9;
  double x_sum = 0.0, y_sum = 0.0;
  for (const auto & c : corners) {
    x_min = std::min(x_min, static_cast<double>(c.x));
    x_max = std::max(x_max, static_cast<double>(c.x));
    y_min = std::min(y_min, static_cast<double>(c.y));
    y_max = std::max(y_max, static_cast<double>(c.y));
    x_sum += c.x;
    y_sum += c.y;
  }
  const double x_mean = x_sum / static_cast<double>(corners.size());
  const double y_mean = y_sum / static_cast<double>(corners.size());
  const double board_w = x_max - x_min;
  const double board_h = y_max - y_min;

  p.mean_x = std::clamp(x_mean / static_cast<double>(img_size.width), 0.0, 1.0);
  p.mean_y = std::clamp(y_mean / static_cast<double>(img_size.height), 0.0, 1.0);

  // ROS 2 边到边归一化位置
  const double avail_w = static_cast<double>(img_size.width) - board_w;
  const double avail_h = static_cast<double>(img_size.height) - board_h;
  p.x = (avail_w > 1.0) ? std::clamp((x_mean - board_w * 0.5) / avail_w, 0.0, 1.0) : p.mean_x;
  p.y = (avail_h > 1.0) ? std::clamp((y_mean - board_h * 0.5) / avail_h, 0.0, 1.0) : p.mean_y;

  cv::Point2f ul, ur, dr, dl;
  outside_corners(corners, pattern_size, ul, ur, dr, dl);
  const double area = quad_area(ul, ur, dr, dl);
  p.size = std::sqrt(area / (static_cast<double>(img_size.width) * img_size.height));

  // 四角最大偏离直角量，兼容 pitch/yaw/diagonal skew 且对纯面内旋转保持为 0
  const double d0 = corner_angle_from_right(dl, ul, ur);
  const double d1 = corner_angle_from_right(ul, ur, dr);
  const double d2 = corner_angle_from_right(ur, dr, dl);
  const double d3 = corner_angle_from_right(dr, dl, ul);
  const double max_dev = std::max({d0, d1, d2, d3});
  p.skew = std::min(1.0, 2.0 * max_dev);
  return p;
}

double Calibrator::param_l1(const SampleParams & a, const SampleParams & b)
{
  return std::abs(a.x - b.x) + std::abs(a.y - b.y) + std::abs(a.size - b.size) +
         std::abs(a.skew - b.skew);
}

double Calibrator::compute_linear_error(
  const std::vector<int> & inliers, const cv::Mat & K, const cv::Mat & D,
  const cv::Mat & R, const cv::Mat & P, DistortionModel model) const
{
  if (inliers.empty() || K.empty() || P.empty()) return -1.0;
  const int w = pattern_size_.width;
  const int h = pattern_size_.height;
  if (w < 3 && h < 3) return 0.0;

  cv::Mat P3 = P(cv::Range(0, 3), cv::Range(0, 3)).clone();
  double err_sq_sum = 0.0;
  size_t count = 0;

  for (int idx : inliers) {
    const auto & corners = samples_[idx].corners;
    std::vector<cv::Point2f> und;
    if (model == DistortionModel::Fisheye) {
      cv::fisheye::undistortPoints(corners, und, K, D, R, P3);
    } else {
      cv::undistortPoints(corners, und, K, D, R, P3);
    }
    if (und.size() != static_cast<size_t>(w * h)) continue;

    // 每一行（与 ROS 2 MonoCalibrator.linear_error 一致：计算 RMS 直线度误差）
    if (w >= 3) {
      for (int r = 0; r < h; r++) {
        const cv::Point2f & a = und[r * w];
        const cv::Point2f & b = und[r * w + w - 1];
        for (int c = 1; c < w - 1; c++) {
          const double e = point_to_line_dist(und[r * w + c], a, b);
          err_sq_sum += e * e;
          count++;
        }
      }
    }
    // 每一列（非对称圆点阵相邻行错开半格，按同奇偶行分列计算直线度）
    if (config_.pattern_type == PatternType::AsymmetricCircles) {
      if (h >= 5) {
        for (int c = 0; c < w; c++) {
          for (int parity = 0; parity < 2; parity++) {
            int first_r = parity;
            int last_r = first_r;
            while (last_r + 2 < h) last_r += 2;
            if (last_r - first_r < 4) continue;
            const cv::Point2f & a = und[first_r * w + c];
            const cv::Point2f & b = und[last_r * w + c];
            for (int r = first_r + 2; r < last_r; r += 2) {
              const double e = point_to_line_dist(und[r * w + c], a, b);
              err_sq_sum += e * e;
              count++;
            }
          }
        }
      }
    } else if (h >= 3) {
      for (int c = 0; c < w; c++) {
        const cv::Point2f & a = und[c];
        const cv::Point2f & b = und[(h - 1) * w + c];
        for (int r = 1; r < h - 1; r++) {
          const double e = point_to_line_dist(und[r * w + c], a, b);
          err_sq_sum += e * e;
          count++;
        }
      }
    }
  }
  return count > 0 ? std::sqrt(err_sq_sum / static_cast<double>(count)) : 0.0;
}

bool Calibrator::calibrate_camera()
{
  const int n_total = static_cast<int>(samples_.size());
  const int min_req = std::max(4, config_.min_samples);
  if (n_total < min_req || img_size_.width <= 0 || img_size_.height <= 0) return false;

  const auto base_obj = object_points();
  const DistortionModel model = config_.distortion_model;
  const bool use_ro = config_.use_release_object &&
                      config_.pattern_type == PatternType::Chessboard &&
                      model != DistortionModel::Fisheye;

  struct SolveOut
  {
    cv::Mat K, D, R, P;
    std::vector<cv::Mat> rvecs, tvecs;
    std::vector<double> std_dev_intrinsics;
    std::vector<cv::Point3f> new_obj_pts;
    std::vector<double> active_rms;
    bool ok = false;
  };

  auto solve_subset = [&](const std::vector<int> & active, bool with_std_dev = false) -> SolveOut {
    SolveOut out;
    if (static_cast<int>(active.size()) < 4) return out;

    out.R = cv::Mat::eye(3, 3, CV_64F);

    if (model == DistortionModel::Fisheye) {
      std::vector<std::vector<cv::Point3d>> obj_d;
      std::vector<std::vector<cv::Point2d>> img_d;
      obj_d.reserve(active.size());
      img_d.reserve(active.size());
      std::vector<cv::Point3d> one_obj_d;
      one_obj_d.reserve(base_obj.size());
      for (const auto & p : base_obj) one_obj_d.emplace_back(p.x, p.y, p.z);

      for (int idx : active) {
        obj_d.push_back(one_obj_d);
        std::vector<cv::Point2d> pts;
        pts.reserve(samples_[idx].corners.size());
        for (const auto & c : samples_[idx].corners) pts.emplace_back(c.x, c.y);
        img_d.push_back(std::move(pts));
      }

      int flags = cv::fisheye::CALIB_RECOMPUTE_EXTRINSIC | cv::fisheye::CALIB_CHECK_COND |
                  cv::fisheye::CALIB_FIX_SKEW;
      if (config_.fix_principal_point) flags |= cv::fisheye::CALIB_FIX_PRINCIPAL_POINT;
      const auto criteria =
        cv::TermCriteria(cv::TermCriteria::COUNT + cv::TermCriteria::EPS, 200, 1e-12);

      auto try_fish = [&](int f) -> bool {
        out.K = cv::Mat::zeros(3, 3, CV_64F);
        out.D = cv::Mat::zeros(4, 1, CV_64F);
        out.rvecs.clear();
        out.tvecs.clear();
        try {
          cv::fisheye::calibrate(
            obj_d, img_d, img_size_, out.K, out.D, out.rvecs, out.tvecs, f, criteria);
          return true;
        } catch (const cv::Exception &) {
          return false;
        }
      };

      if (!try_fish(flags)) {
        // 若因病态外参视图触发 CALIB_CHECK_COND，去掉该标志完成 Pass 1 以便外点剔除
        if (!try_fish(flags & ~cv::fisheye::CALIB_CHECK_COND)) return out;
      }

      out.K.convertTo(out.K, CV_64F);
      out.D = ensure_row_double(out.D);
      out.new_obj_pts = base_obj;

      cv::Mat new_K;
      try {
        cv::fisheye::estimateNewCameraMatrixForUndistortRectify(
          out.K, out.D, img_size_, out.R, new_K, config_.alpha, img_size_, 1.0);
        new_K.convertTo(new_K, CV_64F);
      } catch (const cv::Exception &) {
        new_K = out.K.clone();
      }
      out.P = cv::Mat::zeros(3, 4, CV_64F);
      new_K.copyTo(out.P(cv::Range(0, 3), cv::Range(0, 3)));

      out.active_rms.resize(active.size(), 0.0);
      for (size_t i = 0; i < active.size(); i++) {
        std::vector<cv::Point2d> proj;
        cv::fisheye::projectPoints(obj_d[i], proj, out.rvecs[i], out.tvecs[i], out.K, out.D);
        double sq = 0.0;
        for (size_t j = 0; j < proj.size(); j++) {
          const double dx = img_d[i][j].x - proj[j].x;
          const double dy = img_d[i][j].y - proj[j].y;
          sq += dx * dx + dy * dy;
        }
        out.active_rms[i] = std::sqrt(sq / static_cast<double>(proj.size()));
      }
      out.ok = true;
      return out;
    }

    // PlumbBob / RationalPolynomial
    std::vector<std::vector<cv::Point3f>> obj_pts(active.size(), base_obj);
    std::vector<std::vector<cv::Point2f>> img_pts;
    img_pts.reserve(active.size());
    for (int idx : active) img_pts.push_back(samples_[idx].corners);

    int flags = 0;
    if (model == DistortionModel::RationalPolynomial) flags |= cv::CALIB_RATIONAL_MODEL;
    if (config_.fix_k3) flags |= cv::CALIB_FIX_K3;
    if (config_.fix_principal_point) flags |= cv::CALIB_FIX_PRINCIPAL_POINT;
    if (config_.fix_aspect_ratio) flags |= cv::CALIB_FIX_ASPECT_RATIO;
    if (config_.zero_tangent_dist) flags |= cv::CALIB_ZERO_TANGENT_DIST;
    if (config_.thin_prism_model) flags |= cv::CALIB_THIN_PRISM_MODEL;
    if (config_.tilted_model) flags |= cv::CALIB_TILTED_MODEL;

    const auto criteria =
      cv::TermCriteria(cv::TermCriteria::COUNT + cv::TermCriteria::EPS, 60, 1e-8);

    cv::Mat std_dev_ext, std_dev_obj, per_view_cv;
    try {
      if (use_ro && active.size() >= 10) {
        std::vector<cv::Point3f> new_obj;
        cv::calibrateCameraRO(
          obj_pts, img_pts, img_size_, pattern_size_.width - 1, out.K, out.D, out.rvecs, out.tvecs,
          new_obj, out.std_dev_intrinsics, std_dev_ext, std_dev_obj, per_view_cv,
          flags | cv::CALIB_USE_LU, criteria);
        out.new_obj_pts = new_obj.empty() ? base_obj : std::move(new_obj);
      } else if (with_std_dev) {
        cv::calibrateCamera(
          obj_pts, img_pts, img_size_, out.K, out.D, out.rvecs, out.tvecs,
          out.std_dev_intrinsics, std_dev_ext, per_view_cv, flags | cv::CALIB_USE_LU, criteria);
        out.new_obj_pts = base_obj;
      } else {
        cv::calibrateCamera(
          obj_pts, img_pts, img_size_, out.K, out.D, out.rvecs, out.tvecs,
          flags | cv::CALIB_USE_LU, criteria);
        out.new_obj_pts = base_obj;
      }
    } catch (const cv::Exception &) {
      try {
        if (use_ro && active.size() >= 10) {
          std::vector<cv::Point3f> new_obj;
          cv::calibrateCameraRO(
            obj_pts, img_pts, img_size_, pattern_size_.width - 1, out.K, out.D, out.rvecs, out.tvecs,
            new_obj, out.std_dev_intrinsics, std_dev_ext, std_dev_obj, per_view_cv, flags, criteria);
          out.new_obj_pts = new_obj.empty() ? base_obj : std::move(new_obj);
        } else {
          cv::calibrateCamera(
            obj_pts, img_pts, img_size_, out.K, out.D, out.rvecs, out.tvecs,
            out.std_dev_intrinsics, std_dev_ext, per_view_cv, flags, criteria);
          out.new_obj_pts = base_obj;
        }
      } catch (const cv::Exception &) {
        return out;
      }
    }

    out.K.convertTo(out.K, CV_64F);
    out.D = ensure_row_double(out.D);
    // OpenCV 5 在 CALIB_RATIONAL_MODEL 下会补零输出 1x14；未开 thin_prism/tilted 时裁剪为标准 8 参数
    if (model == DistortionModel::RationalPolynomial && !config_.thin_prism_model &&
        !config_.tilted_model && out.D.cols > 8) {
      out.D = out.D(cv::Range(0, 1), cv::Range(0, 8)).clone();
    }

    cv::Mat new_K =
      cv::getOptimalNewCameraMatrix(out.K, out.D, img_size_, config_.alpha, img_size_, nullptr, false);
    new_K.convertTo(new_K, CV_64F);
    out.P = cv::Mat::zeros(3, 4, CV_64F);
    new_K.copyTo(out.P(cv::Range(0, 3), cv::Range(0, 3)));

    out.active_rms.resize(active.size(), 0.0);
    for (size_t i = 0; i < active.size(); i++) {
      std::vector<cv::Point2f> proj;
      cv::projectPoints(out.new_obj_pts, out.rvecs[i], out.tvecs[i], out.K, out.D, proj);
      double sq = 0.0;
      for (size_t j = 0; j < proj.size(); j++) {
        const double dx = img_pts[i][j].x - proj[j].x;
        const double dy = img_pts[i][j].y - proj[j].y;
        sq += dx * dx + dy * dy;
      }
      out.active_rms[i] = std::sqrt(sq / static_cast<double>(proj.size()));
    }
    out.ok = true;
    return out;
  };

  std::vector<int> active(n_total);
  std::iota(active.begin(), active.end(), 0);

  SolveOut best = solve_subset(active);
  if (!best.ok) return false;

  // 两轮稳健外点剔除（Median + MAD）
  const int max_reject = std::max(
    0, std::min(static_cast<int>(std::floor(n_total * config_.max_outlier_ratio)), n_total - min_req));
  int total_rejected = 0;

  if (config_.enable_outlier_rejection && max_reject > 0) {
    for (int round = 0; round < 2 && total_rejected < max_reject; round++) {
      const double med = median_value(best.active_rms);
      std::vector<double> abs_dev;
      abs_dev.reserve(best.active_rms.size());
      for (double e : best.active_rms) abs_dev.push_back(std::abs(e - med));
      const double mad = median_value(abs_dev);
      const double sigma = 1.4826 * mad;
      const double thresh = std::max(config_.outlier_thresh_px, med + 3.0 * std::max(sigma, 0.05));

      std::vector<std::pair<double, size_t>> bad;
      for (size_t i = 0; i < best.active_rms.size(); i++) {
        if (best.active_rms[i] > thresh) bad.emplace_back(best.active_rms[i], i);
      }
      if (bad.empty()) break;

      std::sort(bad.begin(), bad.end(), [](const auto & a, const auto & b) {
        return a.first > b.first;
      });
      const int allow = max_reject - total_rejected;
      if (static_cast<int>(bad.size()) > allow) bad.resize(allow);

      std::vector<bool> drop_mask(active.size(), false);
      for (const auto & item : bad) drop_mask[item.second] = true;

      std::vector<int> next_active;
      next_active.reserve(active.size() - bad.size());
      for (size_t i = 0; i < active.size(); i++) {
        if (!drop_mask[i]) next_active.push_back(active[i]);
      }

      SolveOut refined = solve_subset(next_active);
      if (!refined.ok) break;
      active = std::move(next_active);
      best = std::move(refined);
      total_rejected += static_cast<int>(bad.size());
    }
  }

  // K 合理性检查
  if (best.K.rows != 3 || best.K.cols != 3) return false;
  for (int r = 0; r < 3; r++) {
    for (int c = 0; c < 3; c++) {
      if (!std::isfinite(best.K.at<double>(r, c))) return false;
    }
  }
  const double fx = best.K.at<double>(0, 0);
  const double fy = best.K.at<double>(1, 1);
  const double cx = best.K.at<double>(0, 2);
  const double cy = best.K.at<double>(1, 2);
  if (fx <= 0.0 || fy <= 0.0) return false;
  if (cx < -0.5 * img_size_.width || cx > 1.5 * img_size_.width ||
      cy < -0.5 * img_size_.height || cy > 1.5 * img_size_.height)
    return false;

  // 构建所有样本的误差（内点用 solver 位姿，外点用 solvePnP 估计精确残差）
  std::vector<int> active_pos(n_total, -1);
  for (size_t i = 0; i < active.size(); i++) active_pos[active[i]] = static_cast<int>(i);

  std::vector<double> per_view_errors(n_total, 0.0);
  std::vector<int> outliers;
  double sum_sq = 0.0;
  double sum_l2 = 0.0;
  double max_err = 0.0;
  size_t total_inlier_pts = 0;

  std::vector<cv::Point3d> eval_obj_d;
  eval_obj_d.reserve(best.new_obj_pts.size());
  for (const auto & p : best.new_obj_pts) eval_obj_d.emplace_back(p.x, p.y, p.z);

  for (int idx = 0; idx < n_total; idx++) {
    const auto & corners = samples_[idx].corners;
    const int apos = active_pos[idx];
    if (apos >= 0) {
      if (model == DistortionModel::Fisheye) {
        std::vector<cv::Point2d> proj;
        cv::fisheye::projectPoints(
          eval_obj_d, proj, best.rvecs[apos], best.tvecs[apos], best.K, best.D);
        double v_sq = 0.0;
        for (size_t j = 0; j < proj.size(); j++) {
          const double dx = corners[j].x - proj[j].x;
          const double dy = corners[j].y - proj[j].y;
          const double d2 = dx * dx + dy * dy;
          const double d = std::sqrt(d2);
          v_sq += d2;
          sum_sq += d2;
          sum_l2 += d;
          max_err = std::max(max_err, d);
        }
        total_inlier_pts += proj.size();
        per_view_errors[idx] = std::sqrt(v_sq / static_cast<double>(proj.size()));
      } else {
        std::vector<cv::Point2f> proj;
        cv::projectPoints(
          best.new_obj_pts, best.rvecs[apos], best.tvecs[apos], best.K, best.D, proj);
        double v_sq = 0.0;
        for (size_t j = 0; j < proj.size(); j++) {
          const double dx = corners[j].x - proj[j].x;
          const double dy = corners[j].y - proj[j].y;
          const double d2 = dx * dx + dy * dy;
          const double d = std::sqrt(d2);
          v_sq += d2;
          sum_sq += d2;
          sum_l2 += d;
          max_err = std::max(max_err, d);
        }
        total_inlier_pts += proj.size();
        per_view_errors[idx] = std::sqrt(v_sq / static_cast<double>(proj.size()));
      }
    } else {
      outliers.push_back(idx);
      cv::Mat rvec, tvec;
      try {
        if (model == DistortionModel::Fisheye) {
          std::vector<cv::Point2f> norm_pts;
          cv::fisheye::undistortPoints(corners, norm_pts, best.K, best.D);
          cv::Mat I3 = cv::Mat::eye(3, 3, CV_64F);
          cv::Mat zeroD;
          if (cv::solvePnP(best.new_obj_pts, norm_pts, I3, zeroD, rvec, tvec, false, cv::SOLVEPNP_IPPE)) {
            cv::solvePnPRefineLM(best.new_obj_pts, norm_pts, I3, zeroD, rvec, tvec);
            std::vector<cv::Point2d> proj;
            cv::fisheye::projectPoints(eval_obj_d, proj, rvec, tvec, best.K, best.D);
            double v_sq = 0.0;
            for (size_t j = 0; j < proj.size(); j++) {
              const double dx = corners[j].x - proj[j].x;
              const double dy = corners[j].y - proj[j].y;
              v_sq += dx * dx + dy * dy;
            }
            per_view_errors[idx] = std::sqrt(v_sq / static_cast<double>(proj.size()));
          } else {
            per_view_errors[idx] = -1.0;
          }
        } else {
          if (cv::solvePnP(best.new_obj_pts, corners, best.K, best.D, rvec, tvec, false, cv::SOLVEPNP_IPPE)) {
            cv::solvePnPRefineLM(best.new_obj_pts, corners, best.K, best.D, rvec, tvec);
            std::vector<cv::Point2f> proj;
            cv::projectPoints(best.new_obj_pts, rvec, tvec, best.K, best.D, proj);
            double v_sq = 0.0;
            for (size_t j = 0; j < proj.size(); j++) {
              const double dx = corners[j].x - proj[j].x;
              const double dy = corners[j].y - proj[j].y;
              v_sq += dx * dx + dy * dy;
            }
            per_view_errors[idx] = std::sqrt(v_sq / static_cast<double>(proj.size()));
          } else {
            per_view_errors[idx] = -1.0;
          }
        }
      } catch (const cv::Exception &) {
        per_view_errors[idx] = -1.0;
      }
    }
  }

  if (total_inlier_pts == 0) return false;

  camera_.camera_matrix = best.K;
  camera_.distort_coeffs = best.D;
  camera_.rectification_matrix = best.R;
  camera_.projection_matrix = best.P;
  camera_.image_size = img_size_;
  camera_.distortion_model = model;
  camera_.rms_error = std::sqrt(sum_sq / static_cast<double>(total_inlier_pts));
  camera_.reproj_error = camera_.rms_error;
  camera_.mean_error = sum_l2 / static_cast<double>(total_inlier_pts);
  camera_.max_error = max_err;
  camera_.linear_error =
    compute_linear_error(active, best.K, best.D, best.R, best.P, model);
  camera_.per_view_errors = std::move(per_view_errors);
  camera_.std_dev_intrinsics = std::move(best.std_dev_intrinsics);
  camera_.inlier_indices = std::move(active);
  camera_.outlier_indices = std::move(outliers);
  camera_.rvecs = std::move(best.rvecs);
  camera_.tvecs = std::move(best.tvecs);
  camera_.refined_object_points = std::move(best.new_obj_pts);

  handeye_ = {};
  calibrated_at_ = now_local_string();
  return true;
}

bool Calibrator::calibrate_handeye()
{
  if (!has_camera()) return false;

  const auto obj =
    camera_.refined_object_points.empty() ? object_points() : camera_.refined_object_points;
  const bool is_fisheye = camera_.distortion_model == DistortionModel::Fisheye;
  const cv::Mat K = camera_.camera_matrix;
  const cv::Mat dist = camera_.distort_coeffs;
  const cv::Mat I3 = cv::Mat::eye(3, 3, CV_64F);
  const cv::Mat zeroD;
  const double err_thresh = std::max(2.0, 3.0 * camera_.rms_error);

  std::vector<cv::Mat> R_gimbal2world_list, t_gimbal2world_list, rvecs, tvecs;
  std::vector<Eigen::Matrix4d> T_g2w_list, T_t2c_list;

  for (const auto & s : samples_) {
    if (!s.has_q) continue;
    Eigen::Matrix3d R_imubody2imuabs = s.q.toRotationMatrix();
    Eigen::Matrix3d R_gimbal2world =
      R_gimbal2imubody_.transpose() * R_imubody2imuabs * R_gimbal2imubody_;

    cv::Mat rvec, tvec;
    bool ok = false;
    double view_rms = 0.0;
    if (is_fisheye) {
      std::vector<cv::Point2f> norm_pts;
      cv::fisheye::undistortPoints(s.corners, norm_pts, K, dist);
      ok = cv::solvePnP(obj, norm_pts, I3, zeroD, rvec, tvec, false, cv::SOLVEPNP_IPPE);
      if (ok) {
        cv::solvePnPRefineLM(obj, norm_pts, I3, zeroD, rvec, tvec);
        std::vector<cv::Point3d> obj_d;
        obj_d.reserve(obj.size());
        for (const auto & p : obj) obj_d.emplace_back(p.x, p.y, p.z);
        std::vector<cv::Point2d> proj;
        cv::fisheye::projectPoints(obj_d, proj, rvec, tvec, K, dist);
        double sq = 0.0;
        for (size_t j = 0; j < proj.size(); j++) {
          const double dx = s.corners[j].x - proj[j].x;
          const double dy = s.corners[j].y - proj[j].y;
          sq += dx * dx + dy * dy;
        }
        view_rms = std::sqrt(sq / static_cast<double>(proj.size()));
      }
    } else {
      ok = cv::solvePnP(obj, s.corners, K, dist, rvec, tvec, false, cv::SOLVEPNP_IPPE);
      if (ok) {
        cv::solvePnPRefineLM(obj, s.corners, K, dist, rvec, tvec);
        std::vector<cv::Point2f> proj;
        cv::projectPoints(obj, rvec, tvec, K, dist, proj);
        double sq = 0.0;
        for (size_t j = 0; j < proj.size(); j++) {
          const double dx = s.corners[j].x - proj[j].x;
          const double dy = s.corners[j].y - proj[j].y;
          sq += dx * dx + dy * dy;
        }
        view_rms = std::sqrt(sq / static_cast<double>(proj.size()));
      }
    }
    if (!ok || view_rms > err_thresh) continue;

    cv::Mat t_gimbal2world = cv::Mat::zeros(3, 1, CV_64F);
    cv::Mat R_gimbal2world_cv;
    cv::eigen2cv(R_gimbal2world, R_gimbal2world_cv);

    R_gimbal2world_list.emplace_back(R_gimbal2world_cv);
    t_gimbal2world_list.emplace_back(t_gimbal2world);
    rvecs.emplace_back(rvec);
    tvecs.emplace_back(tvec);

    Eigen::Matrix4d T_g2w = Eigen::Matrix4d::Identity();
    T_g2w.block<3, 3>(0, 0) = R_gimbal2world;
    T_g2w_list.push_back(T_g2w);

    cv::Mat R_t2c_cv;
    cv::Rodrigues(rvec, R_t2c_cv);
    Eigen::Matrix3d R_t2c;
    cv::cv2eigen(R_t2c_cv, R_t2c);
    Eigen::Matrix4d T_t2c = Eigen::Matrix4d::Identity();
    T_t2c.block<3, 3>(0, 0) = R_t2c;
    T_t2c(0, 3) = tvec.at<double>(0) * 1e-3;
    T_t2c(1, 3) = tvec.at<double>(1) * 1e-3;
    T_t2c(2, 3) = tvec.at<double>(2) * 1e-3;
    T_t2c_list.push_back(T_t2c);
  }

  if (static_cast<int>(rvecs.size()) < kMinHandeye) return false;

  cv::Mat R_camera2gimbal, t_camera2gimbal;
  cv::calibrateHandEye(
    R_gimbal2world_list, t_gimbal2world_list, rvecs, tvecs, R_camera2gimbal, t_camera2gimbal,
    static_cast<cv::HandEyeCalibrationMethod>(config_.handeye_method));
  R_camera2gimbal.convertTo(R_camera2gimbal, CV_64F);
  t_camera2gimbal.convertTo(t_camera2gimbal, CV_64F);
  t_camera2gimbal /= 1e3;

  Eigen::Matrix3d R_camera2gimbal_eigen;
  cv::cv2eigen(R_camera2gimbal, R_camera2gimbal_eigen);
  Eigen::Vector3d t_camera2gimbal_eigen(
    t_camera2gimbal.at<double>(0), t_camera2gimbal.at<double>(1), t_camera2gimbal.at<double>(2));

  Eigen::Matrix4d X = Eigen::Matrix4d::Identity();
  X.block<3, 3>(0, 0) = R_camera2gimbal_eigen;
  X.block<3, 1>(0, 3) = t_camera2gimbal_eigen;

  double rot_err_sum = 0.0;
  double trans_err_sum = 0.0;
  int pairs = 0;
  for (size_t i = 0; i + 1 < T_g2w_list.size(); i++) {
    const Eigen::Matrix4d A = T_g2w_list[i + 1].inverse() * T_g2w_list[i];
    const Eigen::Matrix4d B = T_t2c_list[i + 1] * T_t2c_list[i].inverse();
    const Eigen::Matrix4d AX = A * X;
    const Eigen::Matrix4d XB = X * B;
    const Eigen::Matrix3d R_err = AX.block<3, 3>(0, 0) * XB.block<3, 3>(0, 0).transpose();
    const double tr = std::clamp(0.5 * (R_err.trace() - 1.0), -1.0, 1.0);
    rot_err_sum += std::acos(tr) * (180.0 / M_PI);
    trans_err_sum += (AX.block<3, 1>(0, 3) - XB.block<3, 1>(0, 3)).norm();
    pairs++;
  }

  Eigen::Matrix3d R_gimbal2ideal{{0, -1, 0}, {0, 0, -1}, {1, 0, 0}};
  Eigen::Matrix3d R_camera2ideal = R_gimbal2ideal * R_camera2gimbal_eigen;

  handeye_.R_camera2gimbal = R_camera2gimbal;
  handeye_.t_camera2gimbal = t_camera2gimbal;
  handeye_.ypr_deg = R_camera2ideal.eulerAngles(1, 0, 2) * (180.0 / M_PI);
  handeye_.rot_error_deg = pairs > 0 ? rot_err_sum / pairs : 0.0;
  handeye_.trans_error_m = pairs > 0 ? trans_err_sum / pairs : 0.0;
  handeye_.used_samples = static_cast<int>(rvecs.size());
  calibrated_at_ = now_local_string();
  return true;
}

void Calibrator::init_undistort_maps(
  cv::Size size, cv::Mat & map1, cv::Mat & map2, double alpha) const
{
  if (!has_camera() || size.width <= 0 || size.height <= 0) {
    map1.release();
    map2.release();
    return;
  }

  cv::Mat K = camera_.camera_matrix.clone();
  const double sx = (camera_.image_size.width > 0)
                      ? static_cast<double>(size.width) / camera_.image_size.width
                      : 1.0;
  const double sy = (camera_.image_size.height > 0)
                      ? static_cast<double>(size.height) / camera_.image_size.height
                      : 1.0;
  K.at<double>(0, 0) *= sx;
  K.at<double>(0, 2) *= sx;
  K.at<double>(1, 1) *= sy;
  K.at<double>(1, 2) *= sy;

  const double use_alpha = (alpha >= 0.0) ? alpha : config_.alpha;
  const cv::Mat R = cv::Mat::eye(3, 3, CV_64F);
  cv::Mat new_K;

  if (camera_.distortion_model == DistortionModel::Fisheye) {
    cv::fisheye::estimateNewCameraMatrixForUndistortRectify(
      K, camera_.distort_coeffs, size, R, new_K, use_alpha, size, 1.0);
    cv::fisheye::initUndistortRectifyMap(
      K, camera_.distort_coeffs, R, new_K, size, CV_32FC1, map1, map2);
  } else {
    new_K = cv::getOptimalNewCameraMatrix(
      K, camera_.distort_coeffs, size, use_alpha, size, nullptr, false);
    cv::initUndistortRectifyMap(
      K, camera_.distort_coeffs, R, new_K, size, CV_32FC1, map1, map2);
  }
}

std::string Calibrator::yaml_snippet() const
{
  if (!has_camera()) return {};

  YAML::Emitter out;
  out << YAML::BeginMap;
  if (!calibrated_at_.empty()) {
    out << YAML::Key << "calibrated_at" << YAML::Value << calibrated_at_;
  }
  out << YAML::Comment(fmt::format(
    "RMS: {:.4f}px, Mean: {:.4f}px, Max: {:.4f}px, Linear: {:.4f}px",
    camera_.rms_error, camera_.mean_error, camera_.max_error, camera_.linear_error));
  out << YAML::Key << "distortion_model" << YAML::Value
      << distortion_model_name(camera_.distortion_model);
  out << YAML::Key << "camera_matrix";
  out << YAML::Value << YAML::Flow
      << std::vector<double>(
           camera_.camera_matrix.begin<double>(), camera_.camera_matrix.end<double>());
  out << YAML::Key << "distort_coeffs";
  out << YAML::Value << YAML::Flow
      << std::vector<double>(
           camera_.distort_coeffs.begin<double>(), camera_.distort_coeffs.end<double>());
  if (has_handeye()) {
    out << YAML::Newline;
    out << YAML::Comment(fmt::format(
      "相机同理想情况的偏角: yaw{:.2f} pitch{:.2f} roll{:.2f} degree", handeye_.ypr_deg[0],
      handeye_.ypr_deg[1], handeye_.ypr_deg[2]));
    out << YAML::Key << "R_camera2gimbal";
    out << YAML::Value << YAML::Flow
        << std::vector<double>(
             handeye_.R_camera2gimbal.begin<double>(), handeye_.R_camera2gimbal.end<double>());
    out << YAML::Key << "t_camera2gimbal";
    out << YAML::Value << YAML::Flow
        << std::vector<double>(
             handeye_.t_camera2gimbal.begin<double>(), handeye_.t_camera2gimbal.end<double>());
  }
  out << YAML::Newline << YAML::EndMap;
  return out.c_str();
}

std::string Calibrator::ros2_yaml() const
{
  if (!has_camera()) return {};

  std::ostringstream out;
  const cv::Mat R = camera_.rectification_matrix.empty()
                      ? cv::Mat::eye(3, 3, CV_64F)
                      : camera_.rectification_matrix;
  cv::Mat P = camera_.projection_matrix;
  if (P.empty()) {
    P = cv::Mat::zeros(3, 4, CV_64F);
    camera_.camera_matrix.copyTo(P(cv::Range(0, 3), cv::Range(0, 3)));
  }
  const cv::Mat D = ensure_row_double(camera_.distort_coeffs);

  out << "image_width: " << camera_.image_size.width << "\n";
  out << "image_height: " << camera_.image_size.height << "\n";
  out << "camera_name: " << config_.camera_name << "\n";
  out << "camera_matrix:\n";
  out << "  rows: 3\n";
  out << "  cols: 3\n";
  out << "  data: " << format_flow(camera_.camera_matrix) << "\n";
  out << "distortion_model: " << distortion_model_name(camera_.distortion_model) << "\n";
  out << "distortion_coefficients:\n";
  out << "  rows: 1\n";
  out << "  cols: " << D.cols << "\n";
  out << "  data: " << format_flow(D) << "\n";
  out << "rectification_matrix:\n";
  out << "  rows: 3\n";
  out << "  cols: 3\n";
  out << "  data: " << format_flow(R) << "\n";
  out << "projection_matrix:\n";
  out << "  rows: 3\n";
  out << "  cols: 4\n";
  out << "  data: " << format_flow(P) << "\n";
  return out.str();
}

std::string Calibrator::default_ros2_path() const
{
  namespace fs = std::filesystem;
  fs::path p(result_path_);
  if (p.has_parent_path()) return (p.parent_path() / "ost.yaml").string();
  return "ost.yaml";
}

bool Calibrator::save_ros2_yaml(const std::string & path) const
{
  if (!has_camera()) return false;
  const std::string out_path = path.empty() ? default_ros2_path() : path;
  namespace fs = std::filesystem;
  try {
    const auto parent = fs::path(out_path).parent_path();
    if (!parent.empty()) fs::create_directories(parent);
  } catch (const std::exception &) {
  }
  std::ofstream file(out_path);
  if (!file) return false;
  file << ros2_yaml();
  return static_cast<bool>(file);
}

bool Calibrator::save_yaml() const { return write_yaml(result_path_); }

bool Calibrator::write_yaml(const std::string & path) const
{
  if (!has_camera()) return false;

  namespace fs = std::filesystem;
  try {
    const auto parent = fs::path(path).parent_path();
    if (!parent.empty()) fs::create_directories(parent);
  } catch (const std::exception &) {
  }

  // 保留已有相机等非结果字段，避免冲掉
  YAML::Node keep;
  try {
    keep = YAML::LoadFile(path);
  } catch (const std::exception &) {
  }

  std::ostringstream out;
  out << "# 标定结果（SAVE 写回；标定板参数也在此修改）\n";
  out << "# 仅内参：camera_matrix / distort_coeffs；兼容 ROS 2 ost.yaml\n";
  out << "# 用法见 sdk/cpp/README.md\n\n";
  out << "pattern_type: " << pattern_type_name(config_.pattern_type) << "\n";
  out << "pattern_cols: " << pattern_size_.width << "\n";
  out << "pattern_rows: " << pattern_size_.height << "\n";
  out << "square_size_mm: " << square_size_mm_ << "\n\n";

  const char * cam_keys[] = {"camera_name", "exposure_ms", "gain", "gamma", "vid_pid"};
  bool wrote_cam = false;
  for (const char * key : cam_keys) {
    if (!keep[key]) continue;
    if (!wrote_cam) {
      out << "# 相机（可选；缺省海康 exposure_ms=5 gain=16）\n";
      wrote_cam = true;
    }
    out << key << ": " << keep[key].Scalar() << "\n";
  }
  if (wrote_cam) out << "\n";

  if (!calibrated_at_.empty()) out << "calibrated_at: \"" << calibrated_at_ << "\"\n";
  out << "image_width: " << camera_.image_size.width << "\n";
  out << "image_height: " << camera_.image_size.height << "\n";
  out << "distortion_model: " << distortion_model_name(camera_.distortion_model) << "\n";
  out << "fix_k3: " << (config_.fix_k3 ? "true" : "false") << "\n";
  out << "use_release_object: " << (config_.use_release_object ? "true" : "false") << "\n";
  out << "# 重投影误差 RMS: " << fmt::format("{:.4f}px", camera_.rms_error)
      << " Mean: " << fmt::format("{:.4f}px", camera_.mean_error)
      << " Max: " << fmt::format("{:.4f}px", camera_.max_error)
      << " Linear: " << fmt::format("{:.4f}px", camera_.linear_error) << "\n";
  out << "rms_reproj_error: " << fmt::format("{:.12g}", camera_.rms_error) << "\n";
  out << "mean_reproj_error: " << fmt::format("{:.12g}", camera_.mean_error) << "\n";
  out << "max_reproj_error: " << fmt::format("{:.12g}", camera_.max_error) << "\n";
  out << "linear_error: " << fmt::format("{:.12g}", camera_.linear_error) << "\n";
  out << "inlier_count: " << camera_.inlier_indices.size() << "\n";
  out << "sample_count: " << samples_.size() << "\n";
  out << "camera_matrix: " << format_flow(camera_.camera_matrix) << "\n";
  out << "distort_coeffs: " << format_flow(camera_.distort_coeffs) << "\n";
  if (!camera_.projection_matrix.empty())
    out << "projection_matrix: " << format_flow(camera_.projection_matrix) << "\n";
  if (!camera_.std_dev_intrinsics.empty())
    out << "std_dev_intrinsics: " << format_flow_vec(camera_.std_dev_intrinsics) << "\n";
  if (has_handeye()) {
    out << "# 相机同理想情况的偏角: yaw" << fmt::format("{:.2f}", handeye_.ypr_deg[0])
        << " pitch" << fmt::format("{:.2f}", handeye_.ypr_deg[1]) << " roll"
        << fmt::format("{:.2f}", handeye_.ypr_deg[2]) << " degree\n";
    out << "R_camera2gimbal: " << format_flow(handeye_.R_camera2gimbal) << "\n";
    out << "t_camera2gimbal: " << format_flow(handeye_.t_camera2gimbal) << "\n";
    out << "handeye_rot_error_deg: " << fmt::format("{:.8g}", handeye_.rot_error_deg) << "\n";
    out << "handeye_trans_error_m: " << fmt::format("{:.8g}", handeye_.trans_error_m) << "\n";
  }

  std::ofstream file(path);
  if (!file) return false;
  file << out.str();
  return static_cast<bool>(file);
}

}  // namespace calibration
