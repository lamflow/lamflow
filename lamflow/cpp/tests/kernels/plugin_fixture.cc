// Test-only out-of-tree plugin used by the CLI integration test.
#include "lamflow/plugin.hpp"

#include <cstdint>
#include <stdexcept>

struct PluginMeta {
  int64_t tag;
};
LAMFLOW_DECLARE_TYPE_NAME(PluginMeta, "lamflow.test.PluginMeta")

namespace {

struct PluginValue {
  int64_t value;
};

class PluginScaleKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& contract) {
    contract.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    contract.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    int64_t value = 0;
    if (!cc.Input(0).AsI64(&value)) return lamflow::Status::Ok();
    const int64_t delta = cc.OptionI64("delta", 0);
    cc.Emit(0, lamflow::Packet::FromI64(value + delta));
    cc.CounterAdd("plugin.scaled", 1);
    return lamflow::Status::Ok();
  }
};

class PluginTypedSourceKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& contract) {
    contract.OutputSet<PluginValue>(0);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    cc.Emit(0, lamflow::Packet::Make(PluginValue{42}).At(0));
    cc.SourceDone();
    return lamflow::Status::Ok();
  }
};

class PluginTypedSinkKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& contract) {
    contract.InputSet<PluginValue>(0);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    const auto* value = cc.Input(0).TryGet<PluginValue>();
    if (!value) return cc.Fail("PluginTypedSink received the wrong payload type");
    cc.CounterAdd("plugin.typed_values", value->value);
    return lamflow::Status::Ok();
  }
};

class PluginTaggedSideKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& contract) {
    const size_t video = contract.InputId("VIDEO", 0);
    if (video != LAMFLOW_INVALID_ID) {
      contract.InputSetBuiltin(video, LAMFLOW_TYPE_BUFFER);
    }
    const size_t meta = contract.OutputId("META", 0);
    if (meta != LAMFLOW_INVALID_ID) {
      contract.OutputSet<PluginMeta>(meta);
    }
    contract.RequireSidePacket("calibration");
  }

  lamflow::Status Process(lamflow::Context&) override {
    return lamflow::Status::Ok();
  }
};

class PluginDynamicFanoutKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& contract) {
    contract.InputSetAny(0);
    for (size_t i = 0; i < contract.NumOutputs(); ++i) {
      contract.OutputSetBuiltin(i, LAMFLOW_TYPE_I64);
    }
  }

  lamflow::Status Process(lamflow::Context&) override {
    return lamflow::Status::Ok();
  }
};

class PluginBrokenContractKernel : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract&) {
    throw std::runtime_error("plugin fixture broken contract");
  }

  lamflow::Status Process(lamflow::Context&) override {
    return lamflow::Status::Ok();
  }
};

}  // namespace

LAMFLOW_REGISTER_KERNEL_AS(PluginScaleKernel, "PluginScale")
LAMFLOW_REGISTER_KERNEL_AS(PluginTypedSourceKernel, "PluginTypedSource")
LAMFLOW_REGISTER_KERNEL_AS(PluginTypedSinkKernel, "PluginTypedSink")
LAMFLOW_REGISTER_KERNEL_AS(PluginTaggedSideKernel, "PluginTaggedSide")
LAMFLOW_REGISTER_KERNEL_AS(PluginDynamicFanoutKernel, "PluginDynamicFanout")
LAMFLOW_REGISTER_KERNEL_AS(PluginBrokenContractKernel, "PluginBrokenContract")

LAMFLOW_DEFINE_KERNEL_PLUGIN()
