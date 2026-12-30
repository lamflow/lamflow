/*
 * lamflow/gpu_buffer.h — Cross-plugin zero-copy device buffer & hardware frame ABI.
 *
 * Additive on Core ABI v6 / Plugin ABI v3.
 *
 * Design principles:
 * - Zero dependency on Vulkan, OpenCL, Android NDK, CoreVideo, or FFmpeg headers:
 *   all native handles are carried as opaque pointers / uint64_t handles / POSIX FDs.
 * - Registered under the stable type name "lamflow.gpu.Buffer" via
 *   lamflow_register_type_descriptor (Core ABI v6). Multiple independent plugins
 *   register the identical (type_id, name, sizeof, alignof) idempotently and pass
 *   LamFlowGpuBuffer packets across plugin boundaries without copying pixel or tensor
 *   memory back to host RAM.
 * - Ownership: the producer attaches a refcounted owner_ctx + drop_fn to the
 *   LamFlowPacket. Downstream consumers receive a const LamFlowGpuBuffer* that stays
 *   valid for the lifetime of their LamFlowPacket reference (including fan-out).
 * - Synchronization: the producer populates sync. Consumers on the same GPU API
 *   consume the native sync handle (VkSemaphore timeline, cl_event, or sync_fd) on
 *   the GPU queue without stalling the host. Cross-API or CPU consumers call
 *   lamflow_gpu_buffer_wait(), which invokes sync.wait_fn (or polls sync_fd) without
 *   requiring the consumer to link the producer's GPU runtime.
 */

#ifndef LAMFLOW_GPU_BUFFER_H
#define LAMFLOW_GPU_BUFFER_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "flow.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Contract version of LamFlowGpuBuffer. Checked via struct_size and version. */
#define LAMFLOW_GPU_BUFFER_ABI_VERSION 1u

/* Canonical packet type name registered via lamflow_register_type_descriptor(). */
#define LAMFLOW_GPU_BUFFER_TYPE_NAME "lamflow.gpu.Buffer"

/* Maximum number of planes (e.g., 1 for packed/tensor, 2 for NV12, 3 for I420). */
#define LAMFLOW_GPU_MAX_PLANES 4u

/* Maximum number of tensor dimensions (matches LAMFLOW_MAX_NDIM = 4). */
#define LAMFLOW_GPU_MAX_NDIM 4u

/* Vulkan / GPU device UUID length in bytes (matches VK_UUID_SIZE = 16). */
#define LAMFLOW_GPU_UUID_SIZE 16u

/* External memory handle type bitmask (aligned with VkExternalMemoryHandleTypeFlagBits). */
#define LAMFLOW_GPU_EXT_MEM_OPAQUE_FD_BIT 0x00000001u
#define LAMFLOW_GPU_EXT_MEM_DMA_BUF_BIT   0x00000200u
#define LAMFLOW_GPU_EXT_MEM_AHB_BIT       0x00000400u

/* Native backing handle kind. */
typedef enum LamFlowGpuHandleKind {
  LAMFLOW_GPU_HANDLE_NONE = 0,
  LAMFLOW_GPU_HANDLE_VK_BUFFER = 1,
  LAMFLOW_GPU_HANDLE_VK_IMAGE = 2,
  LAMFLOW_GPU_HANDLE_AHARDWAREBUFFER = 3,
  LAMFLOW_GPU_HANDLE_DMABUF = 4,
  LAMFLOW_GPU_HANDLE_IOSURFACE = 5,
  LAMFLOW_GPU_HANDLE_OPENCL_MEM = 6,
  LAMFLOW_GPU_HANDLE_HOST_BUFFER = 7,
} LamFlowGpuHandleKind;

/* Memory residency / host-access classification. */
typedef enum LamFlowGpuMemorySpace {
  LAMFLOW_GPU_MEMORY_UNKNOWN = 0,
  LAMFLOW_GPU_MEMORY_DEVICE_LOCAL = 1,
  LAMFLOW_GPU_MEMORY_UNIFIED = 2,
  LAMFLOW_GPU_MEMORY_HOST_PINNED = 3,
} LamFlowGpuMemorySpace;

/* Synchronization primitive kind for producer -> consumer ordering. */
typedef enum LamFlowGpuSyncKind {
  LAMFLOW_GPU_SYNC_NONE = 0,
  LAMFLOW_GPU_SYNC_VK_TIMELINE = 1,
  LAMFLOW_GPU_SYNC_FD = 2,
  LAMFLOW_GPU_SYNC_OPENCL_EVENT = 3,
  LAMFLOW_GPU_SYNC_CALLBACK = 4,
} LamFlowGpuSyncKind;

/* Pixel / tensor payload format. */
typedef enum LamFlowGpuFormat {
  LAMFLOW_GPU_FORMAT_UNKNOWN = 0,
  LAMFLOW_GPU_FORMAT_TENSOR = 1,
  LAMFLOW_GPU_FORMAT_R8 = 2,
  LAMFLOW_GPU_FORMAT_RGB8 = 3,
  LAMFLOW_GPU_FORMAT_RGBA8 = 4,
  LAMFLOW_GPU_FORMAT_BGR8 = 5,
  LAMFLOW_GPU_FORMAT_BGRA8 = 6,
  LAMFLOW_GPU_FORMAT_NV12 = 7,
  LAMFLOW_GPU_FORMAT_NV21 = 8,
  LAMFLOW_GPU_FORMAT_I420 = 9,
  LAMFLOW_GPU_FORMAT_RGB_F32 = 10,
  LAMFLOW_GPU_FORMAT_RGB_F16 = 11,
} LamFlowGpuFormat;

/* Memory layout for tensors and images. */
typedef enum LamFlowGpuLayout {
  LAMFLOW_GPU_LAYOUT_UNKNOWN = 0,
  LAMFLOW_GPU_LAYOUT_LINEAR = 1,
  LAMFLOW_GPU_LAYOUT_NHWC = 2,
  LAMFLOW_GPU_LAYOUT_NCHW = 3,
  LAMFLOW_GPU_LAYOUT_OPTIMAL = 4,
} LamFlowGpuLayout;

/* Feature / capability bitflags on LamFlowGpuBuffer::flags. */
#define LAMFLOW_GPU_FLAG_NONE            0u
#define LAMFLOW_GPU_FLAG_HOST_VISIBLE    (1u << 0)
#define LAMFLOW_GPU_FLAG_HOST_COHERENT   (1u << 1)
#define LAMFLOW_GPU_FLAG_HOST_CACHED     (1u << 2)
#define LAMFLOW_GPU_FLAG_READONLY        (1u << 3)
#define LAMFLOW_GPU_FLAG_EXPORTABLE_FD   (1u << 4)
#define LAMFLOW_GPU_FLAG_EXPORTABLE_AHB  (1u << 5)

/* Optional host-wait callback for synchronization. */
typedef int (*LamFlowGpuSyncWaitFn)(void* sync_ctx, uint64_t timeout_ns);

/* Optional host mapping callbacks for host-visible or mappable buffers. */
typedef int (*LamFlowGpuHostMapFn)(void* owner_ctx, void** out_ptr, size_t* out_bytes);
typedef void (*LamFlowGpuHostUnmapFn)(void* owner_ctx, void* mapped_ptr);

/*
 * Optional external memory FD exporter (e.g., vkGetMemoryFdKHR or dup(dmabuf_fd)).
 * On LAMFLOW_OK, *out_fd receives a newly owned POSIX file descriptor that the
 * caller must close (or transfer ownership to vkAllocateMemory import).
 * handle_type is one of LAMFLOW_GPU_EXT_MEM_*_BIT (0 lets producer pick default).
 */
typedef int (*LamFlowGpuExportFdFn)(void* owner_ctx, uint32_t handle_type, int* out_fd);

/* Per-plane geometry descriptor. */
typedef struct LamFlowGpuPlane {
  uint64_t offset;
  uint32_t stride;
  uint32_t height;
  uint64_t modifier;
} LamFlowGpuPlane;

/* Synchronization descriptor. */
typedef struct LamFlowGpuSync {
  uint32_t kind;      /* LamFlowGpuSyncKind */
  uint32_t reserved;
  /*
   * Optional host-side wait callback. Producers SHOULD populate this whenever
   * kind != LAMFLOW_GPU_SYNC_NONE so consumers that do not link the producer's
   * GPU runtime (e.g., CPU fallback or another inference backend) can synchronize
   * safely via lamflow_gpu_buffer_wait().
   */
  LamFlowGpuSyncWaitFn wait_fn;
  void* sync_ctx;
  union {
    struct {
      void* device;          /* VkDevice */
      uint64_t semaphore;    /* VkSemaphore (non-dispatchable handle as uint64_t) */
      uint64_t value;        /* timeline counter value to wait for */
    } vk_timeline;
    struct {
      int fd;                /* Linux/Android sync_file fd (-1 if already signaled) */
      int reserved_fd;
    } sync_fd;
    struct {
      void* event;           /* cl_event */
    } opencl_event;
    uint64_t raw[4];
  } native;
} LamFlowGpuSync;

/* Vulkan VkBuffer backing descriptor. */
typedef struct LamFlowGpuVkBufferHandle {
  void* device;                  /* VkDevice */
  void* physical_device;         /* VkPhysicalDevice */
  void* queue;                   /* VkQueue */
  uint32_t queue_family_index;
  uint32_t memory_type_index;
  uint64_t buffer;               /* VkBuffer */
  uint64_t memory;               /* VkDeviceMemory */
  uint64_t offset;               /* byte offset within memory */
  uint64_t size;                 /* usable payload size in bytes */
  uint64_t allocation_size;      /* VkMemoryAllocateInfo::allocationSize (required for FD import) */
  uint32_t usage;                /* VkBufferUsageFlags */
  uint32_t memory_property_flags;/* VkMemoryPropertyFlags */
  uint32_t external_handle_types;/* bitmask of LAMFLOW_GPU_EXT_MEM_*_BIT */
  uint32_t has_device_uuid;      /* non-zero if device_uuid is populated */
  uint8_t device_uuid[LAMFLOW_GPU_UUID_SIZE];
} LamFlowGpuVkBufferHandle;

/* Vulkan VkImage backing descriptor. */
typedef struct LamFlowGpuVkImageHandle {
  void* device;                  /* VkDevice */
  void* physical_device;         /* VkPhysicalDevice */
  void* queue;                   /* VkQueue */
  uint32_t queue_family_index;
  uint32_t vk_format;            /* VkFormat */
  uint64_t image;                /* VkImage */
  uint64_t image_view;           /* VkImageView (optional, 0 if none) */
  uint64_t memory;               /* VkDeviceMemory (optional, 0 if implicit) */
  uint64_t offset;
  uint64_t allocation_size;
  uint32_t image_layout;         /* VkImageLayout */
  uint32_t usage;                /* VkImageUsageFlags */
  uint32_t external_handle_types;
  uint32_t has_device_uuid;
  uint8_t device_uuid[LAMFLOW_GPU_UUID_SIZE];
} LamFlowGpuVkImageHandle;

/* Android AHardwareBuffer backing descriptor. */
typedef struct LamFlowGpuAhbHandle {
  void* ptr;                     /* AHardwareBuffer* (owned by producer packet) */
  uint32_t ahb_format;           /* AHARDWAREBUFFER_FORMAT_* */
  uint32_t stride_pixels;        /* AHardwareBuffer_Desc::stride */
  uint64_t usage;                /* AHARDWAREBUFFER_USAGE_* */
} LamFlowGpuAhbHandle;

/* Linux DMABUF / DRM PRIME backing descriptor. */
typedef struct LamFlowGpuDmabufHandle {
  int fd;                        /* primary dma-buf fd (owned by producer packet) */
  int plane_fds[LAMFLOW_GPU_MAX_PLANES]; /* optional per-plane fds (-1 if unused) */
  uint32_t drm_fourcc;           /* DRM_FORMAT_* */
  uint32_t reserved;
} LamFlowGpuDmabufHandle;

/* Apple IOSurface backing descriptor. */
typedef struct LamFlowGpuIosurfaceHandle {
  void* ptr;                     /* IOSurfaceRef (retained by producer packet) */
  uint32_t pixel_format;         /* OSType / CVPixelFormatType */
  uint32_t reserved;
} LamFlowGpuIosurfaceHandle;

/* OpenCL cl_mem backing descriptor. */
typedef struct LamFlowGpuOpenclHandle {
  void* context;                 /* cl_context */
  void* command_queue;           /* cl_command_queue (optional) */
  void* mem;                     /* cl_mem */
  uint64_t offset;
  uint64_t size;
} LamFlowGpuOpenclHandle;

/* Host-pinned / zero-copy host buffer descriptor. */
typedef struct LamFlowGpuHostHandle {
  void* ptr;
  uint64_t size;
} LamFlowGpuHostHandle;

/*
 * Cross-plugin device buffer / hardware frame packet payload.
 * Stored as the custom payload of an LamFlowPacket whose type_id is
 * lamflow_type_id(LAMFLOW_GPU_BUFFER_TYPE_NAME).
 */
typedef struct LamFlowGpuBuffer {
  uint32_t struct_size;          /* must be sizeof(LamFlowGpuBuffer) */
  uint32_t version;              /* must be LAMFLOW_GPU_BUFFER_ABI_VERSION */
  uint32_t handle_kind;          /* LamFlowGpuHandleKind */
  uint32_t memory_space;         /* LamFlowGpuMemorySpace */
  uint32_t format;               /* LamFlowGpuFormat */
  uint32_t layout;               /* LamFlowGpuLayout */
  uint32_t flags;                /* LAMFLOW_GPU_FLAG_* bitmask */
  int32_t dtype;                 /* LamFlowDType (e.g. LAMFLOW_DTYPE_U8, F32, F16) */

  uint32_t width;                /* image width in pixels (0 if pure tensor) */
  uint32_t height;               /* image height in pixels (0 if pure tensor) */
  uint32_t channels;             /* channel count (0 if unknown) */
  uint32_t ndim;                 /* tensor rank (0..LAMFLOW_GPU_MAX_NDIM) */
  int64_t tensor_shape[LAMFLOW_GPU_MAX_NDIM];

  uint64_t byte_size;            /* total payload bytes */
  uint32_t plane_count;          /* 0..LAMFLOW_GPU_MAX_PLANES */
  uint32_t reserved0;
  LamFlowGpuPlane planes[LAMFLOW_GPU_MAX_PLANES];

  /* Optional direct host pointer (valid if non-NULL after sync wait). */
  void* host_ptr;
  /* Optional dynamic host map/unmap hooks (e.g., vkMapMemory / clEnqueueMapBuffer). */
  LamFlowGpuHostMapFn host_map;
  LamFlowGpuHostUnmapFn host_unmap;
  /* Optional fresh POSIX FD exporter for cross-device / cross-API zero-copy import. */
  LamFlowGpuExportFdFn export_memory_fd;

  /* Producer-private context passed to host_map, host_unmap, export_memory_fd. */
  void* owner_ctx;

  /* Synchronization metadata. */
  LamFlowGpuSync sync;

  /* Backing native handle. */
  union {
    LamFlowGpuVkBufferHandle vk_buffer;
    LamFlowGpuVkImageHandle vk_image;
    LamFlowGpuAhbHandle ahb;
    LamFlowGpuDmabufHandle dmabuf;
    LamFlowGpuIosurfaceHandle iosurface;
    LamFlowGpuOpenclHandle opencl_mem;
    LamFlowGpuHostHandle host_buffer;
    uint64_t raw[16];
  } handle;
} LamFlowGpuBuffer;

/* Zero-initialize a descriptor with struct_size and version populated. */
static inline void lamflow_gpu_buffer_init(LamFlowGpuBuffer* buf) {
  if (!buf) return;
  memset(buf, 0, sizeof(*buf));
  buf->struct_size = (uint32_t)sizeof(LamFlowGpuBuffer);
  buf->version = LAMFLOW_GPU_BUFFER_ABI_VERSION;
  buf->sync.native.sync_fd.fd = -1;
}

/* Compute the deterministic FNV-1a type ID for "lamflow.gpu.Buffer". */
static inline uint64_t lamflow_gpu_buffer_type_id(void) {
  return lamflow_type_id(LAMFLOW_GPU_BUFFER_TYPE_NAME);
}

/*
 * Register "lamflow.gpu.Buffer" in the runtime type registry (idempotent across
 * all plugins in the same process). Returns LAMFLOW_OK on success.
 */
static inline int lamflow_gpu_buffer_register_type(void) {
#ifdef __cplusplus
  const size_t alignment = alignof(LamFlowGpuBuffer);
#else
  const size_t alignment = _Alignof(LamFlowGpuBuffer);
#endif
  return lamflow_register_type_descriptor(
      lamflow_gpu_buffer_type_id(),
      LAMFLOW_GPU_BUFFER_TYPE_NAME,
      sizeof(LamFlowGpuBuffer),
      alignment);
}

/* Validate basic ABI and structural invariants of a descriptor. */
static inline int lamflow_gpu_buffer_validate(const LamFlowGpuBuffer* buf) {
  if (!buf) return LAMFLOW_ERR_INVALID_ARG;
  if (buf->struct_size != (uint32_t)sizeof(LamFlowGpuBuffer)) {
    return LAMFLOW_ERR_INVALID_ARG;
  }
  if (buf->version != LAMFLOW_GPU_BUFFER_ABI_VERSION) {
    return LAMFLOW_ERR_UNSUPPORTED;
  }
  if (buf->ndim > LAMFLOW_GPU_MAX_NDIM || buf->plane_count > LAMFLOW_GPU_MAX_PLANES) {
    return LAMFLOW_ERR_INVALID_ARG;
  }
  if (buf->handle_kind == LAMFLOW_GPU_HANDLE_NONE) {
    return LAMFLOW_ERR_INVALID_ARG;
  }
  if (buf->handle_kind == LAMFLOW_GPU_HANDLE_DMABUF && buf->handle.dmabuf.fd < 0) {
    return LAMFLOW_ERR_INVALID_ARG;
  }
  if (buf->handle_kind == LAMFLOW_GPU_HANDLE_AHARDWAREBUFFER && !buf->handle.ahb.ptr) {
    return LAMFLOW_ERR_INVALID_ARG;
  }
  if (buf->handle_kind == LAMFLOW_GPU_HANDLE_IOSURFACE && !buf->handle.iosurface.ptr) {
    return LAMFLOW_ERR_INVALID_ARG;
  }
  return LAMFLOW_OK;
}

/*
 * Export a fresh POSIX file descriptor referencing the underlying memory.
 * Caller takes ownership of *out_fd and must close it (or pass it to an API
 * that consumes ownership such as VkImportMemoryFdInfoKHR).
 */
static inline int lamflow_gpu_buffer_export_fd(const LamFlowGpuBuffer* buf,
                                              uint32_t handle_type,
                                              int* out_fd) {
  if (!buf || !out_fd) return LAMFLOW_ERR_INVALID_ARG;
  *out_fd = -1;
  if (buf->export_memory_fd) {
    return buf->export_memory_fd(buf->owner_ctx, handle_type, out_fd);
  }
  return LAMFLOW_ERR_UNSUPPORTED;
}

/*
 * Wait on the buffer's synchronization primitive on the host.
 * - LAMFLOW_GPU_SYNC_NONE: immediate LAMFLOW_OK.
 * - If sync.wait_fn is provided: invokes sync.wait_fn(sync.sync_ctx, timeout_ns)
 *   for any sync kind (including VK_TIMELINE, OPENCL_EVENT, SYNC_FD, CALLBACK).
 * - Otherwise for VK_TIMELINE / OPENCL_EVENT without wait_fn: returns
 *   LAMFLOW_ERR_UNSUPPORTED so callers know a native GPU wait is required.
 */
static inline int lamflow_gpu_buffer_wait(const LamFlowGpuBuffer* buf, uint64_t timeout_ns) {
  if (!buf) return LAMFLOW_ERR_INVALID_ARG;
  if (buf->sync.kind == LAMFLOW_GPU_SYNC_NONE) return LAMFLOW_OK;
  if (buf->sync.wait_fn) {
    return buf->sync.wait_fn(buf->sync.sync_ctx, timeout_ns);
  }
  if (buf->sync.kind == LAMFLOW_GPU_SYNC_FD && buf->sync.native.sync_fd.fd < 0) {
    return LAMFLOW_OK;
  }
  return LAMFLOW_ERR_UNSUPPORTED;
}

/*
 * Wrap a heap-allocated LamFlowGpuBuffer in a custom LamFlowPacket value.
 * buf must stay valid until drop_fn(buf) is invoked by the runtime.
 * Returns a zero-initialized (empty) LamFlowPacket on validation/registration failure.
 */
static inline LamFlowPacket lamflow_gpu_buffer_make_packet(
    LamFlowGpuBuffer* buf,
    int64_t timestamp,
    void (*drop_fn)(void*)) {
  LamFlowPacket empty;
  memset(&empty, 0, sizeof(empty));
  empty.timestamp = LAMFLOW_TS_UNSET;
  if (lamflow_gpu_buffer_validate(buf) != LAMFLOW_OK || !drop_fn) {
    return empty;
  }
  if (lamflow_gpu_buffer_register_type() != LAMFLOW_OK) {
    return empty;
  }
  LamFlowPacket pkt;
  pkt.payload = buf;
  pkt.type_id = lamflow_gpu_buffer_type_id();
  pkt.timestamp = timestamp;
  pkt.owner = NULL;
  pkt.drop_fn = drop_fn;
  return pkt;
}

/*
 * Borrow the immutable LamFlowGpuBuffer from an LamFlowPacket.
 * Returns NULL if pkt is NULL or does not carry a valid LamFlowGpuBuffer.
 */
static inline const LamFlowGpuBuffer* lamflow_gpu_buffer_from_packet(const LamFlowPacket* pkt) {
  if (!pkt || !pkt->payload) return NULL;
  if (pkt->type_id != lamflow_gpu_buffer_type_id()) {
    return NULL;
  }
  const LamFlowGpuBuffer* buf = (const LamFlowGpuBuffer*)pkt->payload;
  if (lamflow_gpu_buffer_validate(buf) != LAMFLOW_OK) {
    return NULL;
  }
  return buf;
}

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif  /* LAMFLOW_GPU_BUFFER_H */
