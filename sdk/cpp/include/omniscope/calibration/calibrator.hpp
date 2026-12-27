#ifndef CALIBRATION__CALIBRATOR_HPP
#define CALIBRATION__CALIBRATOR_HPP

#include <Eigen/Dense>
#include <opencv2/opencv.hpp>
#include <string>
#include <vector>

namespace calibration
{

enum class PatternType
{
  Chessboard,
  Circles,
  AsymmetricCircles
};

enum class DistortionModel
{
  PlumbBob,
  RationalPolynomial,
  Fisheye
};

inline const char * pattern_type_name(PatternType type)
{
  switch (type) {
    case PatternType::Chessboard:
      return "chessboard";
    case PatternType::Circles:
      return "circles";
    case PatternType::AsymmetricCircles:
      return "acircles";
  }
  return "chessboard";
}

inline const char * distortion_model_name(DistortionModel model)
{
  switch (model) {
    case DistortionModel::PlumbBob:
      return "plumb_bob";
    case DistortionModel::RationalPolynomial:
      return "rational_polynomial";
    case DistortionModel::Fisheye:
      return "equidistant";
  }
  return "plumb_bob";
}

bool parse_pattern_type(const std::string & s, PatternType & out);
bool parse_distortion_model(const std::string & s, DistortionModel & out);

struct CalibratorConfig
{
  PatternType pattern_type = PatternType::Chessboard;
  int pattern_cols = 11;
  int pattern_rows = 8;
  double square_size_mm = 40.0;
  DistortionModel distortion_model = DistortionModel::PlumbBob;
  bool fix_k3 = false;  // 默认 false，对齐 ROS 2 5 参数 plumb_bob
  bool fix_principal_point = false;
  bool fix_aspect_ratio = false;
  bool zero_tangent_dist = false;
  bool thin_prism_model = false;
  bool tilted_model = false;
  bool use_release_object = false;  // 启用 cv::calibrateCameraRO
  bool use_sb_detector = true;      // 启用 cv::findChessboardCornersSB
  bool enable_outlier_rejection = true;
  double outlier_thresh_px = 0.5;
  double max_outlier_ratio = 0.25;
  int min_samples = 20;
  double min_param_dist = 0.16;  // ROS 2 归一化 L1 新颖度距离阈值
  double border_margin_px = 2.0;
  double min_sharpness = 0.0;  // 0 表示不按清晰度拒收
  double alpha = 0.0;          // getOptimalNewCameraMatrix free scaling (ROS 2 默认 0)
  std::string camera_name = "camera";
  int handeye_method = cv::CALIB_HAND_EYE_PARK;
  Eigen::Matrix3d R_gimbal2imubody = Eigen::Matrix3d::Identity();
};

// 与 ROS 2 camera_calibration 对齐的四维归一化采样描述：X / Y / Size / Skew
struct SampleParams
{
  double x = 0;          // 边到边归一化位置 [0, 1]
  double y = 0;          // 边到边归一化位置 [0, 1]
  double size = 0;       // sqrt(棋盘格面积 / 图像面积)
  double skew = 0;       // 归一化偏斜 [0, 1]（min(1, 2*max|angle - pi/2|)）
  double mean_x = 0;     // 原始归一化中心 mean.x / img_w
  double mean_y = 0;     // 原始归一化中心 mean.y / img_h
  double sharpness = 0;  // 角点邻域拉普拉斯清晰度诊断值
};

struct Progress
{
  double x = 0;  // 0~1，覆盖度
  double y = 0;
  double size = 0;
  double skew = 0;
  int n = 0;
  int n_with_q = 0;
  int quadrant_counts[4] = {0, 0, 0, 0};  // Q2(左上), Q1(右上), Q3(左下), Q4(右下)
  bool goodenough = false;
};

struct CameraResult
{
  cv::Mat camera_matrix;         // 3x3 CV_64F
  cv::Mat distort_coeffs;        // 1xN CV_64F
  cv::Mat rectification_matrix;  // 3x3 CV_64F (单位阵)
  cv::Mat projection_matrix;     // 3x4 CV_64F
  cv::Size image_size;
  DistortionModel distortion_model = DistortionModel::PlumbBob;
  double reproj_error = -1;  // 全局 RMS（px，兼容旧字段）
  double rms_error = -1;
  double mean_error = -1;
  double max_error = -1;
  double linear_error = -1;  // ROS 2 直线度误差（px）
  std::vector<double> per_view_errors;
  std::vector<double> std_dev_intrinsics;
  std::vector<int> inlier_indices;
  std::vector<int> outlier_indices;
  std::vector<cv::Mat> rvecs;
  std::vector<cv::Mat> tvecs;
  std::vector<cv::Point3f> refined_object_points;
};

struct HandeyeResult
{
  cv::Mat R_camera2gimbal;
  cv::Mat t_camera2gimbal;
  Eigen::Vector3d ypr_deg = Eigen::Vector3d::Zero();
  double rot_error_deg = -1;
  double trans_error_m = -1;
  int used_samples = 0;
};

class Calibrator
{
public:
  /// 从 calibration/result.yaml 读标定板与模型配置（缺省 11×8 / 40mm / plumb_bob）
  Calibrator();

  /// 兼容旧构造：显式指定棋盘格与 IMU 外参
  Calibrator(
    int pattern_cols, int pattern_rows, double square_size_mm,
    const Eigen::Matrix3d & R_gimbal2imubody);

  /// 完整配置构造
  explicit Calibrator(const CalibratorConfig & config);

  const CalibratorConfig & config() const { return config_; }
  void set_config(const CalibratorConfig & cfg);

  /// refine=false：快检（预览）；true：全分辨率 SB 鞍点检测或自适应 cornerSubPix（入库/离线）
  bool detect(
    const cv::Mat & img, std::vector<cv::Point2f> & corners, SampleParams & params,
    bool refine = true) const;

  void refine_corners(const cv::Mat & img, std::vector<cv::Point2f> & corners) const;
  SampleParams sample_params(const std::vector<cv::Point2f> & corners, cv::Size img_size) const;
  double compute_sharpness(
    const cv::Mat & img, const std::vector<cv::Point2f> & corners) const;

  bool is_good_sample(const SampleParams & params) const;

  // q 为空则只用于内参；返回 false 表示与已有样本太接近（除非 ignore_novelty=true）
  bool add_sample(
    const std::vector<cv::Point2f> & corners, const SampleParams & params, cv::Size img_size,
    const Eigen::Quaterniond * q, bool ignore_novelty = false);

  void drop_last();
  bool drop_sample(int index);
  int drop_outliers();
  void reset();

  Progress progress() const;
  int size() const { return static_cast<int>(samples_.size()); }

  bool calibrate_camera();
  bool calibrate_handeye();

  bool has_camera() const { return camera_.reproj_error >= 0; }
  bool has_handeye() const { return handeye_.t_camera2gimbal.rows == 3; }

  const CameraResult & camera() const { return camera_; }
  const HandeyeResult & handeye() const { return handeye_; }
  const std::string & calibrated_at() const { return calibrated_at_; }
  void set_calibrated_at(std::string t) { calibrated_at_ = std::move(t); }

  void init_undistort_maps(
    cv::Size size, cv::Mat & map1, cv::Mat & map2, double alpha = -1.0) const;

  std::string yaml_snippet() const;
  /// 写回 result.yaml（含 calibrated_at 与扩展诊断）；路径见 result_path()
  bool save_yaml() const;
  /// 输出 ROS 2 camera_info_manager 兼容 YAML（ost.yaml）
  std::string ros2_yaml() const;
  bool save_ros2_yaml(const std::string & path = "") const;
  const std::string & result_path() const { return result_path_; }
  void set_result_path(std::string path) { result_path_ = std::move(path); }

  struct SampleView
  {
    std::vector<cv::Point2f> corners;
    SampleParams params;
    bool has_q = false;
  };

  cv::Size pattern_size() const { return pattern_size_; }
  double square_size_mm() const { return square_size_mm_; }
  std::vector<cv::Point3f> board_points() const { return object_points(); }
  std::vector<SampleView> sample_views() const;

  static constexpr const char * kResultRel = "calibration/result.yaml";
  static constexpr const char * kResultPath = kResultRel;  // 兼容旧代码
  static constexpr int kMinSamples = 20;
  static constexpr int kMinHandeye = 5;

private:
  struct Sample
  {
    std::vector<cv::Point2f> corners;
    SampleParams params;
    Eigen::Quaterniond q = Eigen::Quaterniond::Identity();
    bool has_q = false;
  };

  CalibratorConfig config_;
  cv::Size pattern_size_;
  double square_size_mm_;
  Eigen::Matrix3d R_gimbal2imubody_;
  cv::Size img_size_;
  std::string result_path_;

  std::vector<Sample> samples_;
  CameraResult camera_;
  HandeyeResult handeye_;
  std::string calibrated_at_;

  void invalidate_results();
  bool write_yaml(const std::string & path) const;
  std::string default_ros2_path() const;
  static std::string resolve_result_path();

  std::vector<cv::Point3f> object_points() const;
  bool canonicalize_and_validate(
    std::vector<cv::Point2f> & corners, cv::Size img_size) const;
  double compute_linear_error(
    const std::vector<int> & inliers, const cv::Mat & K, const cv::Mat & D,
    const cv::Mat & R, const cv::Mat & P, DistortionModel model) const;
  static SampleParams compute_params(
    const std::vector<cv::Point2f> & corners, cv::Size img_size, cv::Size pattern_size);
  static double param_l1(const SampleParams & a, const SampleParams & b);
  static std::string now_local_string();
};

}  // namespace calibration

#endif  // CALIBRATION__CALIBRATOR_HPP
