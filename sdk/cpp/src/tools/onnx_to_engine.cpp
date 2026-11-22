#include <NvInfer.h>
#include <NvOnnxParser.h>

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace
{
class Logger : public nvinfer1::ILogger
{
public:
  void log(Severity severity, const char * msg) noexcept override
  {
    if (!msg) return;
    const char * tag = "INFO";
    if (severity == Severity::kERROR) tag = "ERROR";
    else if (severity == Severity::kWARNING) tag = "WARN";
    else if (severity > Severity::kINFO) return;
    std::cerr << "[Export RT Engine] " << tag << " " << msg << "\n";
  }
};

void usage()
{
  std::cerr << "Usage: omniscope_engine <model.onnx> -o <model.engine> [--fp16|--fp32]\n"
            << "  不带精度参数时保持 ONNX 原有精度。\n";
}

}  // namespace

int main(int argc, char ** argv)
{
  std::string onnx;
  std::string out;
  bool fp16 = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "-o" && i + 1 < argc) out = argv[++i];
    else if (arg == "--fp16") fp16 = true;
    else if (arg == "--fp32") fp16 = false;
    else if (arg == "-h" || arg == "--help") {
      usage();
      return 0;
    } else if (onnx.empty()) onnx = arg;
    else {
      usage();
      return 2;
    }
  }
  if (onnx.empty() || out.empty()) {
    usage();
    return 2;
  }

  Logger logger;
  auto builder = nvinfer1::createInferBuilder(logger);
  if (!builder) return 1;
  const auto flag = 1u << static_cast<unsigned>(nvinfer1::NetworkDefinitionCreationFlag::kEXPLICIT_BATCH);
  auto network = builder->createNetworkV2(flag);
  auto parser = nvonnxparser::createParser(*network, logger);
  if (!parser->parseFromFile(onnx.c_str(), static_cast<int>(nvinfer1::ILogger::Severity::kWARNING))) {
    std::cerr << "[Export RT Engine] failed to parse " << onnx << "\n";
    return 1;
  }
  auto config = builder->createBuilderConfig();
  if (fp16 && builder->platformHasFastFp16()) {
    config->setFlag(nvinfer1::BuilderFlag::kFP16);
  }
  auto plan = builder->buildSerializedNetwork(*network, *config);
  if (!plan) {
    std::cerr << "[Export RT Engine] build failed\n";
    return 1;
  }
  std::ofstream file(out, std::ios::binary);
  if (!file) {
    std::cerr << "[Export RT Engine] cannot write " << out << "\n";
    return 1;
  }
  file.write(static_cast<const char *>(plan->data()), plan->size());
  std::cout << "[Export RT Engine] wrote " << out << " (" << plan->size() << " bytes)\n";
#if NV_TENSORRT_MAJOR < 10
  parser->destroy();
  network->destroy();
  config->destroy();
  plan->destroy();
  builder->destroy();
#else
  delete parser;
  delete network;
  delete config;
  delete plan;
  delete builder;
#endif
  return 0;
}
