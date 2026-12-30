#include <jni.h>
#include <android/log.h>
#include <lamflow/flow.hpp>
#include <lamflow/gpu_buffer.hpp>

namespace {

class SmokeAddOffset final : public lamflow::Kernel {
 public:
  static void GetContract(lamflow::Contract& c) {
    c.InputSetBuiltin(0, LAMFLOW_TYPE_I64);
    c.OutputSetBuiltin(0, LAMFLOW_TYPE_I64);
  }

  lamflow::Status BeginRun(lamflow::Context& cc) override {
    return LoadOptions(cc);
  }

  lamflow::Status OnOptionsUpdated(lamflow::Context& cc) override {
    return LoadOptions(cc);
  }

  lamflow::Status Process(lamflow::Context& cc) override {
    if (cc.InputIsEmpty(0)) return LAMFLOW_OK;
    int64_t v = 0;
    if (!cc.Input(0).AsI64(&v)) {
      return cc.Fail("SmokeAddOffset expects i64 input");
    }
    cc.Emit(0, lamflow::Packet::FromI64(v + offset_).At(cc.InputTimestamp()));
    return LAMFLOW_OK;
  }

 private:
  lamflow::Status LoadOptions(lamflow::Context& cc) {
    const int64_t next = cc.OptionI64("offset", 0);
    if (next < 0) {
      return cc.Fail("offset must be >= 0");
    }
    offset_ = next;
    return LAMFLOW_OK;
  }

  int64_t offset_ = 0;
};

LAMFLOW_REGISTER_KERNEL(SmokeAddOffset);

}  // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_dev_lamflow_smoke_SmokeActivity_nativeGpuBufferTypeId(JNIEnv*, jclass) {
  lamflow::gpu::RegisterType();
  const uint64_t tid = lamflow::gpu::TypeId();
  __android_log_print(ANDROID_LOG_INFO, "LamFlowSmoke",
                      "Loaded smoke_native (ABI=%u, gpu_type_id=%llu)",
                      lamflow_abi_version(),
                      static_cast<unsigned long long>(tid));
  return static_cast<jlong>(tid);
}
