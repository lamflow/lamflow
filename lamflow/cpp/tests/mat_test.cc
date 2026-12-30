#include "lamflow/mat.hpp"

#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

static_assert(
    std::is_same<decltype(std::declval<const lamflow::MatView &>().data()),
                 const void *>::value,
    "MatView::data() must return const void*");

namespace {

int g_tracked_destructions = 0;
struct TrackedPacketValue {
  ~TrackedPacketValue() { ++g_tracked_destructions; }
};

struct ClobberErrorOnDrop {
  ~ClobberErrorOnDrop() {
    ++g_tracked_destructions;
    // Trigger an unrelated C ABI error to verify FromPacket captured its own error first.
    (void)lamflow_mat_new(99, nullptr, LAMFLOW_DTYPE_U8);
  }
};

struct ReentrantToPacketState {
  lamflow::Mat *mat = nullptr;
  int release_calls = 0;
  int conversion_failures = 0;
  std::string error;
};

void release_reentrant_to_packet(void *user_data) {
  auto *state = static_cast<ReentrantToPacketState *>(user_data);
  ++state->release_calls;
  try {
    auto packet = state->mat->ToPacket();
    (void)packet;
  } catch (const std::runtime_error &error) {
    ++state->conversion_failures;
    state->error = error.what();
  }
}

void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

template <typename F> void require_invalid(F &&fn, const char *message) {
  bool caught = false;
  try {
    fn();
  } catch (const std::runtime_error &) {
    caught = true;
  }
  require(caught, message);
}

} // namespace

int main() {
  try {
    lamflow_mat_free(nullptr);
    require(lamflow_mat_clone(nullptr) == nullptr,
            "null clone must fail safely");
    LamFlowPacket null_packet = lamflow_mat_to_packet(nullptr);
    require(null_packet.payload == nullptr && null_packet.owner == nullptr,
            "null mat conversion must return an empty packet");

    const int64_t bad_ndim[] = {2, 2, 2, 2};
    require(lamflow_mat_new(4, bad_ndim, LAMFLOW_DTYPE_U8) == nullptr,
            "Mat must reject non-2D/HWC shapes");
    require(lamflow_mat_new(2, nullptr, LAMFLOW_DTYPE_U8) == nullptr,
            "Mat must reject a null shape");
    const int64_t bad_dtype[] = {2, 2};
    require(lamflow_mat_new(2, bad_dtype, 99) == nullptr,
            "Mat must reject an unknown dtype");
    const int64_t overflow[] = {std::numeric_limits<int64_t>::max(), 2};
    require(lamflow_mat_new(2, overflow, LAMFLOW_DTYPE_F64) == nullptr,
            "Mat must reject overflowing layouts");

    const int64_t shape[] = {2, 3, 2};
    auto mat = lamflow::Mat::New(3, shape, LAMFLOW_DTYPE_U8);
    require(mat.View().readonly(), "Mat::View must be read-only");
    require(mat.View().rows() == 2 && mat.View().cols() == 3 &&
                mat.View().channels() == 2,
            "Mat view dimensions are wrong");
    require(mat.View().is_contiguous(), "new Mat must be contiguous");

    // Valid exclusive-borrow sequence: finish every use of the mutable view
    // before cloning.  Cloning while `writable` is live would violate the
    // MutableMatView contract.
    {
      auto writable = mat.MutableView();
      require(!writable.readonly(), "mutable Mat view must be writable");
      auto *bytes = static_cast<unsigned char *>(writable.data());
      for (int i = 0; i < 12; ++i)
        bytes[i] = static_cast<unsigned char>(i + 1);
    }

    auto clone = mat.Clone();
    {
      auto writable = mat.MutableView();
      std::memset(writable.data(), 9, 12);
    }
    const auto *clone_bytes =
        static_cast<const unsigned char *>(clone.View().data());
    for (int i = 0; i < 12; ++i) {
      require(clone_bytes[i] == static_cast<unsigned char>(i + 1),
              "Mat clone must isolate later copy-on-write mutations");
    }

    auto packet = std::move(mat).ToPacket();
    require(packet.type_id() == LAMFLOW_TYPE_BUFFER,
            "Mat conversion must preserve the BUFFER type id");
    packet.At(42);
    require(packet.SetMetadata("frame", int64_t{7}) == LAMFLOW_OK,
            "packet metadata setup failed");

    auto roundtrip = lamflow::Mat::FromPacket(std::move(packet));
    auto restored = std::move(roundtrip).ToPacket();
    require(restored.Timestamp() == 42, "Mat roundtrip lost packet timestamp");
    int64_t frame = 0;
    require(restored.Metadata("frame", &frame) && frame == 7,
            "Mat roundtrip lost packet metadata");
    LamFlowBuffer restored_buffer{};
    require(restored.AsBuffer(&restored_buffer),
            "Mat packet lost its buffer view");
    require(restored_buffer.ndim == 3 && restored_buffer.shape[0] == 2 &&
                restored_buffer.shape[1] == 3 && restored_buffer.shape[2] == 2,
            "Mat roundtrip changed its shape");
    const auto *restored_bytes =
        static_cast<const unsigned char *>(restored_buffer.data);
    for (int i = 0; i < 12; ++i) {
      require(restored_bytes[i] == 9,
              "Mat packet roundtrip changed its contents");
    }

    require_invalid(
        [] {
          auto scalar = lamflow::Packet::FromI64(1);
          auto invalid = lamflow::Mat::FromPacket(std::move(scalar));
          (void)invalid;
        },
        "Mat must reject non-BUFFER packets");

    // A failed conversion consumes the local packet just like the engine-owned case.
    // Its foreign payload must be released exactly once rather than leaked.
    auto local = lamflow::Packet::Make<TrackedPacketValue>({});
    g_tracked_destructions = 0;
    require_invalid(
        [&] {
          auto invalid = lamflow::Mat::FromPacket(std::move(local));
          (void)invalid;
        },
        "Mat must reject local custom-type packets without leaking them");
    require(g_tracked_destructions == 1,
            "rejected local packet payload must be destroyed exactly once");

    LamFlowPacket rejected = lamflow_packet_from_i64(1, 0);
    void *rejected_owner = rejected.owner;
    require(rejected_owner != nullptr, "scalar packet must be engine-owned");
    require(lamflow_mat_from_packet(&rejected) == nullptr,
            "raw Mat conversion must reject non-BUFFER packets");
    require(rejected.owner == rejected_owner &&
                rejected.type_id == LAMFLOW_TYPE_I64,
            "failed Mat conversion must preserve caller packet ownership");
    lamflow_packet_drop(&rejected);

    LamFlowMat *raw = lamflow_mat_new(3, shape, LAMFLOW_DTYPE_U8);
    require(raw != nullptr, "raw Mat construction failed");
    LamFlowBuffer raw_view{};
    require(lamflow_mat_as_buffer(raw, &raw_view) == LAMFLOW_OK,
            "raw Mat read view failed");
    require((raw_view.flags & LAMFLOW_BUF_FLAG_READONLY) != 0,
            "raw Mat read view must be marked read-only");
    require(lamflow_mat_make_mutable_buffer(raw, &raw_view) == LAMFLOW_OK,
            "raw Mat mutable view failed");
    require((raw_view.flags & LAMFLOW_BUF_FLAG_READONLY) == 0,
            "raw Mat mutable view must not be marked read-only");
    require(lamflow_mat_as_buffer(raw, nullptr) == LAMFLOW_ERR_INVALID_ARG,
            "null view output must be rejected");
    require(lamflow_mat_make_mutable_buffer(nullptr, &raw_view) ==
                LAMFLOW_ERR_INVALID_ARG,
            "null mutable Mat must be rejected");
    lamflow_mat_free(raw);

    unsigned char adopted_bytes[12];
    for (int i = 0; i < 12; ++i)
      adopted_bytes[i] = static_cast<unsigned char>(i + 1);
    LamFlowBuffer adopted{};
    adopted.data = adopted_bytes;
    adopted.shape[0] = 2;
    adopted.shape[1] = 3;
    adopted.shape[2] = 2;
    adopted.strides[0] = 6;
    adopted.strides[1] = 2;
    adopted.strides[2] = 1;
    adopted.ndim = 3;
    adopted.dtype = LAMFLOW_DTYPE_U8;
    adopted.flags = LAMFLOW_BUF_FLAG_READONLY;
    adopted.device = LAMFLOW_DEVICE_CPU;

    ReentrantToPacketState reentrant;
    auto adopted_packet = lamflow::Packet::AdoptBuffer(
        adopted, release_reentrant_to_packet, &reentrant);
    auto reentrant_mat = lamflow::Mat::FromPacket(std::move(adopted_packet));
    reentrant.mat = &reentrant_mat;
    {
      auto writable = reentrant_mat.MutableView();
      require(!writable.readonly(), "adopted Mat must detach on mutation");
      static_cast<unsigned char *>(writable.data())[0] = 77;
    }
    require(reentrant.release_calls == 1,
            "CoW must release the adopted buffer exactly once");
    require(reentrant.conversion_failures == 1,
            "reentrant ToPacket must fail while the Mat is mutating");
    require(reentrant.error.find("busy with a mutable operation") !=
                std::string::npos,
            "reentrant ToPacket must report the busy Mat");
    require(!reentrant_mat.empty(),
            "failed reentrant ToPacket must preserve Mat ownership");
    {
      auto view = reentrant_mat.View();
      require(view.data() != adopted_bytes,
              "Mat must own the detached buffer after CoW");
      require(static_cast<const unsigned char *>(view.data())[0] == 77,
              "Mat must remain usable after reentrant ToPacket fails");
    }
    LamFlowMat *reentrant_handle = reentrant_mat.release();
    require(reentrant_handle != nullptr,
            "Mat must retain a freeable handle after reentrant ToPacket fails");
    lamflow_mat_free(reentrant_handle);
    require(reentrant.release_calls == 1,
            "freeing the detached Mat must not release the old buffer again");

    // is_contiguous must reject negative shape/stride axes even when a trailing axis has extent 0.
    LamFlowBuffer bad_zero_shape{};
    bad_zero_shape.ndim = 2;
    bad_zero_shape.dtype = LAMFLOW_DTYPE_U8;
    bad_zero_shape.shape[0] = -1;
    bad_zero_shape.shape[1] = 0;
    bad_zero_shape.strides[0] = 0;
    bad_zero_shape.strides[1] = 1;
    require(!lamflow::MatView(bad_zero_shape).is_contiguous(),
            "MatView::is_contiguous must reject negative shape before a zero axis");
    require(!lamflow::MutableMatView(bad_zero_shape).is_contiguous(),
            "MutableMatView::is_contiguous must reject negative shape before a zero axis");

    LamFlowBuffer bad_zero_stride{};
    bad_zero_stride.ndim = 2;
    bad_zero_stride.dtype = LAMFLOW_DTYPE_U8;
    bad_zero_stride.shape[0] = 2;
    bad_zero_stride.shape[1] = 0;
    bad_zero_stride.strides[0] = -4;
    bad_zero_stride.strides[1] = 1;
    require(!lamflow::MatView(bad_zero_stride).is_contiguous(),
            "MatView::is_contiguous must reject negative stride before a zero axis");
    require(!lamflow::MutableMatView(bad_zero_stride).is_contiguous(),
            "MutableMatView::is_contiguous must reject negative stride before a zero axis");

    LamFlowBuffer valid_zero{};
    valid_zero.ndim = 2;
    valid_zero.dtype = LAMFLOW_DTYPE_U8;
    valid_zero.shape[0] = 2;
    valid_zero.shape[1] = 0;
    valid_zero.strides[0] = 0;
    valid_zero.strides[1] = 1;
    require(lamflow::MatView(valid_zero).is_contiguous(),
            "MatView::is_contiguous must accept a valid zero-element buffer");

    // FromPacket must preserve lamflow_mat_from_packet's error even if dropping the
    // rejected packet overwrites thread-local lamflow_last_error().
    {
      auto pkt = lamflow::Packet::Make<ClobberErrorOnDrop>({});
      g_tracked_destructions = 0;
      bool caught_clobber = false;
      std::string clobber_error;
      try {
        auto invalid = lamflow::Mat::FromPacket(std::move(pkt));
        (void)invalid;
      } catch (const std::runtime_error &error) {
        caught_clobber = true;
        clobber_error = error.what();
      }
      require(caught_clobber && g_tracked_destructions == 1,
              "rejected ClobberErrorOnDrop packet must throw and drop once");
      require(clobber_error.find("lamflow_mat_from_packet") != std::string::npos,
              "FromPacket must preserve lamflow_mat_from_packet error across drop_fn");
    }

    // Same preservation check for an engine-owned adopted BUFFER rejected by Mat
    // (1D buffer is valid as a BUFFER packet, invalid for 2D/3D Mat).
    {
      unsigned char bytes_1d[4] = {1, 2, 3, 4};
      LamFlowBuffer buf_1d{};
      buf_1d.data = bytes_1d;
      buf_1d.shape[0] = 4;
      buf_1d.strides[0] = 1;
      buf_1d.ndim = 1;
      buf_1d.dtype = LAMFLOW_DTYPE_U8;
      buf_1d.flags = LAMFLOW_BUF_FLAG_READONLY;
      buf_1d.device = LAMFLOW_DEVICE_CPU;
      int adopted_releases = 0;
      auto clobber_release = [](void *user_data) {
        ++(*static_cast<int *>(user_data));
        (void)lamflow_mat_new(99, nullptr, LAMFLOW_DTYPE_U8);
      };
      auto pkt_1d = lamflow::Packet::AdoptBuffer(buf_1d, clobber_release, &adopted_releases);
      bool caught_1d = false;
      std::string error_1d;
      try {
        auto invalid = lamflow::Mat::FromPacket(std::move(pkt_1d));
        (void)invalid;
      } catch (const std::runtime_error &error) {
        caught_1d = true;
        error_1d = error.what();
      }
      require(caught_1d && adopted_releases == 1,
              "rejected 1D adopted BUFFER must throw and release once");
      require(error_1d.find("lamflow_mat_from_packet") != std::string::npos,
              "FromPacket must preserve lamflow_mat_from_packet error across adopted release");
    }

    std::cout << "mat_test passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "mat_test failed: " << error.what() << '\n';
    return 1;
  }
}
