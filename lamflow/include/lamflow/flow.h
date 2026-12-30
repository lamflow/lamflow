/*
 * flow.h — Flow 引擎 C ABI(设计基准)
 *
 * 这是手写的权威定义;正式实现里由 cbindgen 从 Rust 的 ffi.rs 生成等价的一份。
 * 所有跨界结构体布局稳定(Rust 侧 #[repr(C)])。纯 C 头,C/C++ 均可包含。
 *
 * 通用约定
 *  - 返回 LamFlowStatus 的函数:0 = 成功;失败时可用 lamflow_last_error() 取可读描述。
 *  - 传入的 const char* 仅在调用期间被读取,引擎会自行拷贝需要留存的部分。
 *  - 返回的 const char*(错误、名字、options、dump)由引擎持有;
 *    生命周期见各函数注释,调用方不得 free。
 *  - LamFlowContext* / LamFlowContract* 仅在对应回调期间有效,算子不得存留。
 */
#ifndef LAMFLOW_H_
#define LAMFLOW_H_

#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- ABI 版本 ----------
 * 动态链接时 header 与 .so 版本不一致会导致结构体布局错乱。
 * 宿主启动时应校验 lamflow_abi_version() == LAMFLOW_ABI_VERSION;
 * lamflow_graph_new 内部亦会校验,不匹配返回 NULL 并置错误。 */
#define LAMFLOW_ABI_VERSION 6u
uint32_t lamflow_abi_version(void);
/* Additive host Runtime identity & capability queries (Core ABI v6, v0.10.x+). */
const char* lamflow_runtime_version(void);
uint64_t lamflow_host_features(void);

/* ---------- 状态码 ---------- */
typedef int32_t LamFlowStatus; /* 0 = OK */
#define LAMFLOW_OK 0
#define LAMFLOW_ERR_INVALID_ARG 1  /* 配置/参数非法(端口名未定义、拓扑不合法等)*/
#define LAMFLOW_ERR_NOT_FOUND 2    /* 名字查不到(kernel 未注册、端口不存在)*/
#define LAMFLOW_ERR_KERNEL 3       /* 算子回调返回失败或抛异常 */
#define LAMFLOW_ERR_PANIC 4        /* Rust 侧 catch_unwind 兜底 */
#define LAMFLOW_ERR_WOULD_BLOCK 5  /* 非阻塞接口:队列满 / 暂无数据 */
#define LAMFLOW_ERR_TIMEOUT 6      /* 带超时接口:超时 */
#define LAMFLOW_ERR_CANCELLED 7    /* 图已被 cancel */
#define LAMFLOW_ERR_CLOSED 8       /* 端口已关闭 / 图已终止 */
#define LAMFLOW_ERR_ABI 9          /* ABI 版本不匹配 */
#define LAMFLOW_ERR_UNSUPPORTED 10 /* 配置用到了本版本尚未实现的特性(不静默忽略)*/
#define LAMFLOW_ERR_STATE 11       /* 图状态不允许该操作(如 start 两次、未 start 就 send)*/

/* 最近一次失败的可读描述(线程局部)。仅在下一次本线程调用 flow_* 之前有效。
 * 成功路径不保证清空,只应在拿到非 0 状态或 NULL 句柄后读取。
 * 诊断文本中的内嵌 NUL 统一转义为两个可见字符 \0,不会截断后续内容。该规则适用于
 * lamflow_last_error、lamflow_graph_last_error、Graph/KernelRunner termination 及 EndRun error。 */
const char* lamflow_last_error(void);

/* ---------- 日志 ----------
 * 不设置则引擎静默(不抢占 stdout)。回调可能在任意工作线程被调用,须自行加锁。
 * 引擎保证:调用本回调时**不持有任何引擎内部锁** —— 因此回调里可以安全地做加锁、
 * 抢 GIL 之类的重活,不会与引擎形成锁序环。但请勿在回调内调用 lamflow_graph_* 接口。
 * 替换或清除回调会等待使用旧 (cb, user) 的已开始分发全部结束;正常返回后即可释放旧 user。
 * 若从回调自身调用本接口,当前回调无法等待自己,此时只等待其他线程;调用方仍须保证
 * 旧 user 至少存活到当前回调返回。 */
typedef enum {
  LAMFLOW_LOG_ERROR = 0,
  LAMFLOW_LOG_WARN = 1,
  LAMFLOW_LOG_INFO = 2,
  LAMFLOW_LOG_DEBUG = 3
} LamFlowLogLevel;
void lamflow_set_log_callback(void (*cb)(void* user, LamFlowLogLevel level, const char* msg), void* user);

/* ---------- 时间戳哨兵 ----------
 * 数值空间划分:
 *   UNSET < UNSTARTED < PRE_STREAM < MIN ... MAX < POST_STREAM < ONE_OVER_POST_STREAM < DONE
 * 其中 [MIN, MAX] 为普通数据区间;PRE_STREAM/POST_STREAM 为流首/流尾单包位置;
 * DONE 表示端口已关闭且不会再有数据。 */
#define LAMFLOW_TS_UNSET INT64_MIN
#define LAMFLOW_TS_UNSTARTED (INT64_MIN + 1)
#define LAMFLOW_TS_PRE_STREAM (INT64_MIN + 2)
#define LAMFLOW_TS_MIN (INT64_MIN + 3)
#define LAMFLOW_TS_MAX (INT64_MAX - 3)
#define LAMFLOW_TS_POST_STREAM (INT64_MAX - 2)
#define LAMFLOW_TS_ONE_OVER_POST_STREAM (INT64_MAX - 1)
#define LAMFLOW_TS_DONE INT64_MAX

/* 端口序号无效值(by-tag 查询失败时返回)*/
#define LAMFLOW_INVALID_ID ((size_t)-1)

/* ---------- 不透明句柄 ---------- */
typedef struct LamFlowGraph LamFlowGraph;
typedef struct LamFlowInput LamFlowInput;       /* 图输入口句柄(热路径免查表)*/
typedef struct LamFlowPoller LamFlowPoller;
typedef struct LamFlowKernelRunner LamFlowKernelRunner;
typedef struct LamFlowContext LamFlowContext;   /* 回调期借用 */
typedef struct LamFlowContract LamFlowContract; /* get_contract 期借用 */
typedef struct LamFlowMat LamFlowMat;           /* CPU 2D/HWC BUFFER 矩阵句柄 */

/* ---------- Packet(跨界表示)----------
 * 三种所有权语义,由 owner 字段区分:
 *  1) 宿主/算子新建:owner=NULL,drop_fn 非空。提交给引擎(send/emit)后引擎接管,
 *     内部以引用计数持有,引用归零时调用一次 drop_fn。
 *  2) 引擎借出(lamflow_ctx_input / lamflow_ctx_side_packet / observer 回调):owner 非空,**借用**,
 *     调用方不得 drop、不得在回调结束后继续使用。**不得直接把借用包传给任何消费
 *     所有权的接口**(send / try_send / emit / add_packet / set_side_packet /
 *     kernel_runner_add_input / kernel_runner_set_side_packet 等):
 *     必须先 lamflow_packet_clone,再移交那份调用方拥有的克隆;原借用包只在文档规定的
 *     回调 / Context 生命周期内有效。
 *  3) 引擎移交(lamflow_poller_next_status/timeout):owner 非空且已为宿主递增引用,
 *     宿主**必须**调 lamflow_packet_drop,否则泄漏。
 * payload==NULL 表示空包(仅携带时间戳,用于时间戳边界 / 关流)。
 *
 * timestamp 约定:提交时若为 LAMFLOW_TS_UNSET,引擎自动继承当前 input_timestamp
 * (与 lamflow_ctx_forward 行为一致);图输入口上提交 UNSET 则视为非法。 */
typedef struct {
  void* payload;                  /* 数据指针,视为不可变共享 */
  uint64_t type_id;               /* 类型标识,见 lamflow_type_id 说明 */
  int64_t timestamp;
  void* owner;                    /* 引擎内部引用句柄;NULL = 无主 */
  void (*drop_fn)(void* payload); /* 由引擎在引用归零时调用一次 */
} LamFlowPacket;

/* 释放一个由调用方持有的包。两种持有形态都能正确处理:
 *   owner != NULL  —— 归还引擎引用(引用归零时引擎调 drop_fn);
 *   owner == NULL  —— 直接调用 drop_fn(未提交的自建包)。
 * **借用**得来的包(lamflow_ctx_input / lamflow_ctx_input_at / lamflow_ctx_side_packet / observer 回调参数)不得调用本函数;
 * 需要取得一份可 drop / 可移交的所有权时,先调用 lamflow_packet_clone。
 * pkt 字段会在任何 drop_fn / 最终 release_fn 之前清零,因此释放回调可重入本函数;
 * 调用后 pkt 保持为空,可安全重复调用。 */
void lamflow_packet_drop(LamFlowPacket* pkt);

/* 可读的调试串,形如 "Packet{type=Buffer[3x224x224 f32], ts=42}"。
 * 返回**线程局部**缓冲,生命周期至本线程下次调用本函数。仅用于日志/排障。 */
const char* lamflow_packet_debug_string(const LamFlowPacket* pkt);

/* Packet metadata is immutable-shared with the payload. Setters require an owned engine packet
 * and use copy-on-write for metadata only; the payload remains zero-copy. */
LamFlowStatus lamflow_packet_set_metadata_i64(LamFlowPacket* pkt, const char* key, int64_t value);
LamFlowStatus lamflow_packet_set_metadata_f64(LamFlowPacket* pkt, const char* key, double value);
LamFlowStatus lamflow_packet_set_metadata_bool(LamFlowPacket* pkt, const char* key, bool value);
LamFlowStatus lamflow_packet_set_metadata_str(LamFlowPacket* pkt, const char* key, const char* value);
/* Metadata getters require a non-NULL out pointer. A NULL out returns false,
 * leaves the caller's output untouched, and reports the failure through
 * lamflow_last_error(). A false return also covers a missing key or type mismatch. */
bool lamflow_packet_metadata_i64(const LamFlowPacket* pkt, const char* key, int64_t* out);
bool lamflow_packet_metadata_f64(const LamFlowPacket* pkt, const char* key, double* out);
bool lamflow_packet_metadata_bool(const LamFlowPacket* pkt, const char* key, bool* out);
/* 返回线程局部借用的 NUL 结尾 UTF-8 字符串:指针不归调用方所有,也不随 pkt
 * 生命周期延长,仅在本线程下次调用 lamflow_packet_metadata_str() 前(或线程退出前)
 * 有效;需保留时必须复制。若 Rust 侧元数据值含嵌入 NUL,本函数返回 false,
 * 通过 lamflow_last_error() 报告错误,且不修改 *out。 */
bool lamflow_packet_metadata_str(const LamFlowPacket* pkt, const char* key, const char** out);
bool lamflow_packet_has_metadata(const LamFlowPacket* pkt, const char* key);
bool lamflow_packet_remove_metadata(LamFlowPacket* pkt, const char* key);
size_t lamflow_packet_metadata_count(const LamFlowPacket* pkt);
/* 返回线程局部 UTF-8 缓冲；下次在同一线程调用本函数后失效。越界或 Rust 侧键含
 * 嵌入 NUL 返回 NULL（含嵌入 NUL 时同时通过 lamflow_last_error() 报告错误）。 */
const char* lamflow_packet_metadata_key_at(const LamFlowPacket* pkt, size_t index);

/* type_id 说明:
 *  引擎只做「相等性」比对,不解释其含义。0..15 为内建类型保留;0 表示「不声明类型」,
 *  引擎跳过校验。
 *
 *  C++ 糖层的取值方式:FNV-1a(typeid(T).name())(修饰名),而非 hash_code ——
 *  后者是实现定义的、不保证跨动态库一致。修饰名跨编译器仍可能不同(GCC/Clang 一致,
 *  MSVC 不同),需要跨工具链互通时用 LAMFLOW_DECLARE_TYPE_NAME 显式指定稳定名。
 *
 *  自定义类型必须注册完整描述符。type_id 必须等于稳定名经 lamflow_type_id() 计算的值；
 *  size 必须非零,align 必须是非零的 2 的幂,且 size 必须是 align 的整数倍(完整 C/C++
 *  对象布局的必要条件)。同一 id/name 的冲突声明也会失败。 */
uint64_t lamflow_type_id(const char* stable_name); /* 失败返回 0，并设置 lamflow_last_error */
LamFlowStatus lamflow_register_type_descriptor(
    uint64_t type_id, const char* name, size_t size, size_t align);
const char* lamflow_type_name(uint64_t type_id); /* 未注册则返回 "type#<id>" 形式 */
size_t lamflow_type_size(uint64_t type_id);      /* 未注册布局则返回 0 */
size_t lamflow_type_align(uint64_t type_id);     /* 未注册布局则返回 0 */

/* ---------- 数据类型模型 ----------
 * 引擎对 payload **完全不作解释**:它只搬引用(引用计数 +1/-1)、只在需要时按
 * type_id 做一次相等性校验。因此**任意数据类型都能在图里流动**,不需要引擎认识它。
 *
 * 有两条路可选:
 *
 *  (1) 任意自定义类型(推荐给纯 C++ / 纯 Rust 管线)
 *      调用方自备 payload 指针与 drop_fn,type_id 自取(C++ 糖层默认用 typeid 哈希)。
 *      引擎零参与,零约束 —— cv::Mat、自定义结构体、模型张量对象都同等对待。
 *
 *  (2) 内建类型(给**跨语言**场景:Python / Go / C# …)
 *      跨语言时对方无法解释一个不透明的 C++ 对象,所以约定了下面这几种布局,
 *      并由引擎负责分配/复制/释放,免去在别的语言里构造 drop_fn。
 *      这些类型对引擎**没有特权**,只是一套双方都认识的内存约定。
 *
 * 下列构造函数返回的包 **owner 非空**(引擎已为调用方持有一份引用):
 *   - 提交给引擎(send / emit)= 移交这份引用,调用方不再负责;
 *   - 不提交 = 必须 lamflow_packet_drop 释放。
 * (对称地,emit/send 也接受 owner==NULL 的自建包,此时引擎会接管 payload+drop_fn。) */
#define LAMFLOW_TYPE_NONE 0u  /* 不声明类型,跳过校验 */
#define LAMFLOW_TYPE_BYTES 1u /* 一维字节块 */
#define LAMFLOW_TYPE_I64 2u
#define LAMFLOW_TYPE_F64 3u
#define LAMFLOW_TYPE_BOOL 4u
#define LAMFLOW_TYPE_STR 5u    /* UTF-8,以 NUL 结尾 */
#define LAMFLOW_TYPE_BUFFER 6u /* N 维带步长缓冲,见 LamFlowBuffer */
/* 7 号预留给「宿主语言原生对象」(如 PyObject),本版本**未启用**,见下方说明。 */
#define LAMFLOW_TYPE_HOST_OBJECT 7u

LamFlowPacket lamflow_packet_from_bytes(const void* data, size_t len, int64_t ts);
LamFlowPacket lamflow_packet_from_i64(int64_t value, int64_t ts);
LamFlowPacket lamflow_packet_from_f64(double value, int64_t ts);
LamFlowPacket lamflow_packet_from_bool(bool value, int64_t ts);
LamFlowPacket lamflow_packet_from_str(const char* utf8, int64_t ts);

/* 接管已注册自定义类型 (>= 16) 的外部对象并返回引擎持有的 Packet (owner != NULL),
 * 可直接调用 lamflow_packet_set_metadata_* / lamflow_packet_clone / lamflow_packet_drop。
 * payload、drop_fn 均须非 NULL 且 type_id 须已通过 lamflow_register_type_descriptor 注册;
 * 校验失败时**不**调用 drop_fn(所有权仍归调用方),返回空 Packet 并设置 lamflow_last_error()。 */
LamFlowPacket lamflow_packet_from_custom(void* payload, uint64_t type_id, int64_t ts,
                                       void (*drop_fn)(void* payload));

/* 读取内建类型;type_id 不符或空包返回 false。pkt 与全部输出指针必须非 NULL:
 * as_bytes 还要求 data/len 均非 NULL。任一指针为 NULL 时返回 false、设置
 * lamflow_last_error(),且不修改任何输出。返回的指针在包存活期间有效。 */
bool lamflow_packet_as_bytes(const LamFlowPacket* pkt, const void** data, size_t* len);
bool lamflow_packet_as_i64(const LamFlowPacket* pkt, int64_t* out);
bool lamflow_packet_as_f64(const LamFlowPacket* pkt, double* out);
bool lamflow_packet_as_bool(const LamFlowPacket* pkt, bool* out);
bool lamflow_packet_as_str(const LamFlowPacket* pkt, const char** out);

/* ---------- 为什么跨语言算子只允许内建类型 ----------
 * 本版本规定:**非 C++/非 Rust 的算子(如 Python)只能收发上面这些内建类型。**
 * 不是实现难度问题,而是为了保持 payload 的**语言中立性**:
 *
 *   图是 YAML 描述的,看不出某个节点是用什么语言写的。一旦允许「宿主语言原生对象」
 *   (PyObject 之类)进入数据流,就出现了两级类型系统 —— 某些包只能在纯 Python
 *   子图里流动,把它接到 C++ 算子上会拿到无法解读的不透明指针,且只在运行时才暴露。
 *   另有一层风险:这类对象的引用归零可能发生在引擎工作线程上,而 Py_DECREF 需要
 *   抢 GIL,是死锁隐患。
 *
 * 结构化数据的表达方式:
 *   - 数值集合(检测框、关键点)→ LAMFLOW_TYPE_BUFFER(N×K),零拷贝且 C++ 可直读;
 *   - 任意元数据            → LAMFLOW_TYPE_STR 装 JSON;
 *   - 配置参数              → 走 node options,本不该进数据流。
 *
 * 若将来确实要开放,用预留的 LAMFLOW_TYPE_HOST_OBJECT,并且必须是**显式选择**:
 * 引擎在 init 阶段已知每个节点的算子语言,可据此拒绝「原生对象端口接到异语言算子」
 * 的拓扑,把运行时故障提前成配置错误。 */

/* ---------- LamFlowBuffer:N 维带步长缓冲 ----------
 * 跨语言传递「大块数值数据」的统一约定 —— 图像、张量、音频帧都是它,不再各设一种类型:
 *     灰度图     ndim=2  shape=[H,W]
 *     彩色图     ndim=3  shape=[H,W,C]      (cv::Mat / numpy HWC)
 *     推理张量   ndim=4  shape=[N,C,H,W]    (模型输入/输出)
 *     音频       ndim=2  shape=[帧数,声道]
 * 语义与 numpy buffer protocol 一致:strides 以**字节**计,行优先无需连续,
 * 第 (i,j,…) 个元素地址 = data + i*strides[0] + j*strides[1] + …
 * 本结构体是**纯 C**,不引入任何图像/张量库依赖(cv::Mat 转换见可选 OpenCV adapter
 * `<lamflow/opencv.hpp>`)。 */
#define LAMFLOW_MAX_DIMS 8

#define LAMFLOW_DTYPE_U8 0
#define LAMFLOW_DTYPE_I8 1
#define LAMFLOW_DTYPE_U16 2
#define LAMFLOW_DTYPE_I16 3
#define LAMFLOW_DTYPE_I32 4
#define LAMFLOW_DTYPE_I64 5
#define LAMFLOW_DTYPE_F16 6
#define LAMFLOW_DTYPE_F32 7
#define LAMFLOW_DTYPE_F64 8

#define LAMFLOW_BUF_FLAG_NONE 0u
#define LAMFLOW_BUF_FLAG_READONLY 1u /* 只读视图(由 as_buffer 取得时置位)*/

#define LAMFLOW_DEVICE_CPU 0 /* 预留:未来可扩展到 GPU 等其它内存空间 */

typedef struct {
  void* data;                     /* 首字节 */
  int64_t shape[LAMFLOW_MAX_DIMS];   /* 各维元素数 */
  int64_t strides[LAMFLOW_MAX_DIMS]; /* 各维字节步长 */
  int32_t ndim;                   /* 1..LAMFLOW_MAX_DIMS */
  int32_t dtype;                  /* LAMFLOW_DTYPE_* */
  uint32_t flags;                 /* LAMFLOW_BUF_FLAG_* */
  int32_t device;                 /* LAMFLOW_DEVICE_* */
  int64_t reserved[2];            /* 预留:置零。见下方 ABI 演进说明 */
} LamFlowBuffer;

/* ABI 演进:本结构体的 reserved 是**一次性预留**,用于未来新增字段(最可能是
 * GPU/其它内存空间的描述)而不改变 sizeof —— 一旦改变布局就必须提升
 * LAMFLOW_ABI_VERSION,所有既有二进制都要重编。构造时请整体清零(C++: LamFlowBuffer b{};
 * C: memset),不要假设未使用字段的内容。 */

size_t lamflow_dtype_size(int32_t dtype);   /* 未知 dtype 返回 0 */
size_t lamflow_dtype_align(int32_t dtype); /* 未知 dtype 返回 0 */

/* 【推荐的零拷贝入口】由**引擎**分配连续缓冲，通过 out 返回可写视图。
 * 在算子回调内，YAML 顶层 buffer_pool_max_bytes > 0 时可复用本 Graph 已释放的
 * 同尺寸存储；无论是否复用，本函数都保证内容清零。宿主线程直接调用时不使用 Graph 池。
 * data 至少满足 dtype 的自然对齐(见 lamflow_dtype_align),因此可安全强转为对应基本类型
 * 指针读写;C ABI 不承诺额外的 SIMD(32/64 字节)对齐,需要时请使用非对齐指令。
 * 调用方(Python 用 numpy、C++ 用 cv::Mat)直接包住
 * out->data 就地写入 —— 全程不发生跨语言引用计数,这避免了「在引擎工作线程上
 * 析构 PyObject 需抢 GIL」的死锁风险。 */
LamFlowPacket lamflow_packet_new_buffer(int32_t ndim, const int64_t* shape, int32_t dtype, int64_t ts,
                                  LamFlowBuffer* out);

/* 高性能变体:取得连续 CPU 缓冲但**不初始化内容**。在算子回调内可从当前 Graph 的
 * buffer 池复用同尺寸存储(池有界,超出容量时正常释放);复用不会改变未初始化语义。
 * 调用方必须在 clone、send、emit、as_buffer 或其它任何读取/共享操作前写满全部字节。
 * 未写满即移交或读取该 Packet 的行为未定义。仅应用于输出会被完整覆写的算子；
 * 需要确定的初始值时继续使用 lamflow_packet_new_buffer。
 * out 必须非 NULL;为 NULL 时返回空 Packet、不分配存储并设置 lamflow_last_error。 */
LamFlowPacket lamflow_packet_new_buffer_uninit(int32_t ndim, const int64_t* shape, int32_t dtype,
                                             int64_t ts, LamFlowBuffer* out);

/* 从外部缓冲**拷贝**一份(最简单也最安全;src 可在返回后立即失效)。
 * 当前仅接受 LAMFLOW_DEVICE_CPU。ndim、dtype、shape、strides、flags、reserved 与可寻址
 * 偏移会在读取 data 前统一校验；未知 flag、非零 reserved、非法/溢出布局均失败并设置
 * lamflow_last_error。源 data/strides 可以不按 dtype 对齐,本函数只做逐字节拷贝；返回的
 * 引擎缓冲满足 dtype 自然对齐。READONLY 只描述源视图，拷贝后的引擎缓冲仍由引擎正常管理。 */
LamFlowPacket lamflow_packet_from_buffer(const LamFlowBuffer* src, int64_t ts);

typedef void (*LamFlowBufferReleaseFn)(void* user_data);

/* 零拷贝接管外部 CPU 缓冲。引擎按值保存 src 描述符，不复制 data：
 *   - 成功后，data 描述的内存与 user_data 所代表的所有权一并移交给 Packet；
 *   - Packet 的最后一个共享引用释放时，release_fn(user_data) 恰好调用一次；
 *   - 失败时不调用 release_fn，所有权仍归调用方。
 *
 * release_fn 必须非 NULL，且允许在任意引擎工作线程调用。src 本身可在返回后失效，
 * 但其描述的内存须保持有效直到 release_fn 被调用。除 lamflow_packet_from_buffer 的
 * 描述符校验外,非空缓冲的 data 基址必须按 dtype 自然对齐,且 shape[i] > 1 的轴步长
 * 必须是 lamflow_dtype_align(dtype) 的倍数;不满足时失败且不调用 release_fn。
 * READONLY 表示底层内存不可写：请求可写视图时会复制；可写且 Packet 独占时，
 * make_mutable_buffer 直接返回原始 data/strides，不复制。 */
LamFlowPacket lamflow_packet_adopt_buffer(const LamFlowBuffer* src, int64_t ts,
                                        LamFlowBufferReleaseFn release_fn, void* user_data);

/* 取只读视图;空包、非 BUFFER 包、pkt 或 out 为 NULL 时返回 false 并设置 lamflow_last_error,
 * 且不修改 out。视图在包存活期间有效。
 * **只读契约**:payload 是引用计数共享的(扇出时多个下游持同一份),
 * 经本函数拿到的 data 不得写入 —— 要就地改写请走 lamflow_packet_make_mutable_buffer。 */
bool lamflow_packet_as_buffer(const LamFlowPacket* pkt, LamFlowBuffer* out);

/* ---------- 引用与写时复制(CoW)----------
 * payload 默认是**不可变共享**:Forward / 扇出只递增引用计数,不拷贝数据。
 * 需要就地改写时用 CoW:独占则零拷贝改写,被共享才复制一份。
 *
 * 「省拷贝」的正确写法(线性管线上全程零拷贝):
 *     LamFlowPacket p = lamflow_ctx_take_input(ctx, 0);   // 先移出输入槽!
 *     LamFlowBuffer buf;
 *     if (lamflow_packet_make_mutable_buffer(&p, &buf) == LAMFLOW_OK) { ...原地写 buf.data... }
 *     lamflow_ctx_emit(ctx, 0, p);                      // 移交给引擎
 *
 * ⚠ 若不 take_input 而只是 as_buffer + clone,上下文仍持有一份引用 ——
 *   引用数 >= 2,CoW 必然复制,省拷贝的意图就落空了。 */

/* 引用计数 +1,得到一份**调用方拥有**的包(不拷贝数据)。用完须 emit/send 或 lamflow_packet_drop。
 * 这是借用包转交所有权的正确方式:clone 返回的包可移交,原借用包仍只在回调/Context 期内有效。
 * payload/owner/drop_fn 均为 NULL 的结构空包没有引用计数,但仍可克隆并保留 timestamp。
 * owner 为空且非结构空的外部包不可克隆:返回空包并设置 lamflow_last_error()。 */
LamFlowPacket lamflow_packet_clone(const LamFlowPacket* pkt);

/* 取得独占可写视图(CoW)。pkt 与全部输出指针必须非 NULL(make_mutable_bytes 还要求
 * data/len 均非 NULL);否则返回 LAMFLOW_ERR_INVALID_ARG、设置 lamflow_last_error(),且不修改 pkt。
 *  - 引用数 == 1 → 原地返回可写视图,**零拷贝**;
 *  - 引用数 > 1  → 复制一份,*pkt 改为指向副本,再返回其可写视图。
 * 前置条件:pkt 必须为调用方所拥有(owner 非空),不能是借用的输入包。
 * 仅支持引擎分配或 adopt 的 BUFFER。Bytes payload 请使用 lamflow_packet_make_mutable_bytes();
 * 其它内建或自定义 payload 不支持可写 BUFFER 视图。返回视图始终满足 dtype 自然对齐。
 * adopt 的可写 BUFFER 在独占时保持原始 strides 并原地修改；READONLY 或共享时复制成连续、
 * 对齐的引擎缓冲。复制共享或 READONLY adopt buffer 可能触发旧 buffer 的 release_fn:
 * 调用期间 *pkt 暂时为空,release_fn 可重入同一 pkt 句柄并观察到空包;成功或失败返回前都会
 * 恢复本次 CoW 的所有权(重入写入的 displaced 值会被释放)。
 * 对自定义 C++ payload 引擎只有 drop_fn、无从复制,返回 LAMFLOW_ERR_INVALID_ARG。 */
LamFlowStatus lamflow_packet_make_mutable_buffer(LamFlowPacket* pkt, LamFlowBuffer* out);
LamFlowStatus lamflow_packet_make_mutable_bytes(LamFlowPacket* pkt, void** data, size_t* len);

/* ---------- Mat:Rust 原生 CPU 2D/HWC 矩阵 ----------
 * Mat 是 BUFFER Packet 的类型化宿主接口,不引入新的 Packet type_id。
 * 内部值没有独立的 Graph Edge、队列、时间戳或 backpressure;转换 Packet 后完全沿用
 * 现有 BUFFER 的发送、轮询、metadata 与 CoW 语义。第一版仅支持 CPU、2D [H,W] 或
 * HWC [H,W,C]、非负 strides;不支持 GPU、CHW、负 stride 和表达式求值。 */

/* 分配连续、清零的 Mat。shape 必须指向 ndim 个 int64_t;失败返回 NULL 并设置
 * lamflow_last_error。ndim 只能为 2 或 3,dtype 使用 LAMFLOW_DTYPE_*。 */
LamFlowMat* lamflow_mat_new(int32_t ndim, const int64_t* shape, int32_t dtype);

/* 接管一个调用方拥有的引擎 BUFFER Packet(owner 非空),保留其 timestamp 与 metadata。
 * 成功时消耗 *pkt 的所有权并将其清零;失败时所有权仍归调用方。借用包(owner 非空但
 * 未移交)和自建外部 payload(owner 为空)不可传入;非 BUFFER 或非法 Mat 布局会失败。 */
LamFlowMat* lamflow_mat_from_packet(LamFlowPacket* pkt);

/* 引用计数 +1,共享同一 payload;后续可写访问按需 CoW。失败返回 NULL。 */
LamFlowMat* lamflow_mat_clone(const LamFlowMat* mat);

/* 释放 Mat。NULL 安全。若在 lamflow_mat_make_mutable_buffer 的 CoW release_fn 中重入,
 * 本次 free 是明确的 no-op:句柄保持存活,且不会在操作结束后自动销毁。调用方必须在操作
 * 返回、且不再使用返回视图后再次调用 lamflow_mat_free。 */
void lamflow_mat_free(LamFlowMat* mat);

/* 取得只读视图。视图在 Mat 存活且未发生可写访问前有效;out 必须非空。 */
LamFlowStatus lamflow_mat_as_buffer(const LamFlowMat* mat, LamFlowBuffer* out);

/* 取得独占可写视图:独占时零拷贝,共享时先 CoW。成功后可写 out->data;视图在 Mat
 * 存活且未再次发生可写访问前有效。out 必须非空。CoW 释放旧 buffer 时 release_fn 可重入:
 * clone/read/mutable/to-packet 返回忙错误,lamflow_mat_free 为 no-op(见其上注释)。 */
LamFlowStatus lamflow_mat_make_mutable_buffer(LamFlowMat* mat, LamFlowBuffer* out);

/* 消耗 Mat 并移交其底层 BUFFER Packet。成功返回 owner 非空的包,调用方须 drop/emit/send;
 * mat 为 NULL 时返回空包并设置 lamflow_last_error。 */
LamFlowPacket lamflow_mat_to_packet(LamFlowMat* mat);

/* ---------- 算子 vtable(C/C++ 提供,Rust 调用)----------
 * 除 process 外均可为 NULL。无状态算子必须将 create 置为 NULL;create 非 NULL 时必须返回
 * 非 NULL 实例指针。返回 NULL 表示构造失败:引擎会在任何生命周期回调前拒绝该实例,且不会
 * 调用 destroy。回调内不得让异常/panic 穿越边界。
 * Initialize 每个实例一次;BeginRun/EndRun 每个 run 一次;Shutdown 在最终销毁前一次。
 * Initialize、BeginRun、EndRun 可 emit;Shutdown 的输出被丢弃。 */
typedef struct {
  void* (*create)(void* factory);
  void (*get_contract)(void* factory, LamFlowContract* out);
  LamFlowStatus (*initialize)(void* self, LamFlowContext* ctx);
  LamFlowStatus (*begin_run)(void* self, LamFlowContext* ctx);
  LamFlowStatus (*process)(void* self, LamFlowContext* ctx);
  LamFlowStatus (*end_run)(void* self, LamFlowContext* ctx, uint32_t kind, const char* error);
  LamFlowStatus (*shutdown)(void* self, LamFlowContext* ctx);
  void (*destroy)(void* self);
} LamFlowKernelVTable;

/* 与 LAMFLOW_ABI_VERSION 相同的核心生命周期 ABI 标记。 */
uint32_t lamflow_kernel_abi_version(void);
#define LAMFLOW_TERMINATION_NORMAL 0u
#define LAMFLOW_TERMINATION_ERROR 1u
#define LAMFLOW_TERMINATION_CANCELLED 2u

typedef enum {
  LAMFLOW_KERNEL_LANGUAGE_UNKNOWN = 0,
  LAMFLOW_KERNEL_LANGUAGE_RUST = 1,
  LAMFLOW_KERNEL_LANGUAGE_CPP = 2,
  LAMFLOW_KERNEL_LANGUAGE_PYTHON = 3,
  LAMFLOW_KERNEL_LANGUAGE_C = 4,
} LamFlowKernelLanguage;

/* Host-side batch descriptors. The arrays and pointed-to names/vtables are borrowed for the
 * duration of lamflow_register_plugin_batch(); the engine copies all registration data. The
 * callback code and any factory storage must remain valid for as long as registered kernels can
 * be instantiated or executed. A dynamic-plugin host must retain the containing DSO; LamFlow's
 * CLI and Python loaders do this until process exit and expose no unload operation. */
typedef struct {
  const char* name;
  const LamFlowKernelVTable* vtable;
  void* factory;
  uint32_t language;
} LamFlowKernelRegistration;

typedef struct {
  uint64_t type_id;
  const char* name;
  size_t size;
  size_t align;
} LamFlowTypeRegistration;

/* Additive Core ABI v6 optional kernel hooks (v0.8.x).
 * LamFlowKernelVTable stays fixed at 8 function pointers (64 bytes on 64-bit).
 * Kernels that support zero-downtime live option updates attach this descriptor via
 * lamflow_register_kernel_hooks() or LamFlowKernelPluginApi::register_kernel_hooks().
 *
 * on_options_updated runs on an engine worker thread with NO internal locks held,
 * strictly serialized against Process/BeginRun/EndRun on the same kernel instance
 * (even when max_in_flight > 1). Inside on_options_updated, ctx exposes the candidate
 * options and version; emit()/forward()/set_next_ts_bound() are disallowed. Returning
 * non-OK rolls back that update without dropping in-flight packets or failing the graph. */
typedef LamFlowStatus (*LamFlowOnOptionsUpdatedFn)(void* self, LamFlowContext* ctx);

typedef struct {
  /* Must be >= sizeof(LamFlowKernelHooks) (or at least offsetof(on_options_updated) + ptr size). */
  uint32_t struct_size;
  LamFlowOnOptionsUpdatedFn on_options_updated;
} LamFlowKernelHooks;

typedef struct {
  const char* name;
  const LamFlowKernelHooks* hooks;
} LamFlowKernelHooksRegistration;

/* 生命周期契约:仅 process 必填。create 为 NULL 时表示无状态算子,self 为 NULL;create
 * 非 NULL 时必须返回非 NULL 实例指针,返回 NULL 表示构造失败,引擎会在任何生命周期回调前
 * 拒绝该实例且不调用 destroy。Initialize 每个 Graph/KernelRunner 实例一次;BeginRun/EndRun
 * 每个 run 一次;Shutdown 在最终销毁前一次。Initialize、BeginRun、EndRun 可 emit;Shutdown 的
 * 输出被丢弃。宿主按尝试顺序逆序调用 Shutdown,包括 Initialize 失败的节点。BeginRun 失败
 * 后,所有已尝试 BeginRun 的节点先收到 EndRun,再进入 Shutdown。EndRun 失败不会替换不可变
 * 的主终止原因,而是保留在 CleanupReport JSON 中。
 *
 * create/get_contract/initialize/begin_run/process/shutdown 的 Context 仅在回调期间有效。
 * factory 是进程生命周期存储。end_run 接收不可变 kind(0 正常,1 错误,2 取消)以及 kind 1
 * 时借用的 NUL 结尾 UTF-8 错误文本,其余情况 error 为 NULL;文本仅在回调期间有效。
 * kind 1 的文本若含内嵌 NUL,会在 C ABI 边界转义为可见的两字符 \0。
 * 异常或 panic 不得穿越 C 边界。回调不得销毁自身的 Graph 或 KernelRunner。 */

/* 注册算子。同名重复注册返回 LAMFLOW_ERR_INVALID_ARG。
 * 生命周期:引擎在本调用内**按值拷贝** *vt 的内容,返回后不再引用该指针 ——
 *   故 vt 可以是**栈上临时量**,无需静态存储。
 *   **factory 例外**:它被长期保存(每次实例化算子时回传给 create/get_contract),
 *   故须指向静态存储或至少活到注册整体可用期的对象(当前为进程生命周期)。
 *   不用 factory 时传 NULL。 */
LamFlowStatus lamflow_register_kernel(const char* name, const LamFlowKernelVTable* vt, void* factory);
LamFlowStatus lamflow_register_kernel_with_language(
    const char* name, const LamFlowKernelVTable* vt, void* factory,
    LamFlowKernelLanguage language);
LamFlowStatus lamflow_register_plugin_batch(
    const LamFlowKernelRegistration* kernels, size_t kernel_count,
    const LamFlowTypeRegistration* types, size_t type_count);
/* Attach optional additive hooks (e.g. on_options_updated) to an already-registered kernel. */
LamFlowStatus lamflow_register_kernel_hooks(const char* name, const LamFlowKernelHooks* hooks);
/* Atomic plugin batch registration including optional additive kernel hooks. */
LamFlowStatus lamflow_register_plugin_batch_with_hooks(
    const LamFlowKernelRegistration* kernels, size_t kernel_count,
    const LamFlowTypeRegistration* types, size_t type_count,
    const LamFlowKernelHooksRegistration* hooks, size_t hooks_count);

/* ---------- 动态算子插件加载(Plugin ABI v3 / Core ABI v6)----------
 * 统一宿主侧动态插件加载:ABI 校验、事务暂存、原子发布、按规范路径幂等去重、
 * POSIX 核心符号 RTLD_GLOBAL 提升以及 DSO 进程生命周期常驻。失败时注册表不变,
 * 诊断信息写入 lamflow_last_error()。 */
#define LAMFLOW_LOAD_PLUGIN_DEFAULT 0u
/* Windows only: use standard LoadLibraryW search order instead of
 * LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS. Ignored on POSIX. */
#define LAMFLOW_LOAD_PLUGIN_USE_DEFAULT_SEARCH 1u

LamFlowStatus lamflow_load_plugin(const char* path);
LamFlowStatus lamflow_load_plugin_ex(const char* path, uint32_t flags);
/* Probe dynamic-link readiness and Plugin ABI v3 / Core ABI v6 compatibility without invoking
 * lamflow_kernel_plugin_register. Out pointers are optional (may be NULL) and written on OK. */
LamFlowStatus lamflow_verify_plugin(
    const char* path, uint32_t* plugin_abi_out, uint32_t* core_abi_out);

/* ---------- Contract:在 get_contract 里声明端口类型约束 ----------
 * 端口的数量与名字来自 YAML,故此处可查询后再逐个声明。
 * 下标越界、非法/未注册 type_id、空或重复 side packet 名，以及回调异常都会使建图失败，
 * 不会静默忽略。 */
size_t lamflow_contract_num_inputs(const LamFlowContract*);
size_t lamflow_contract_num_outputs(const LamFlowContract*);
/* 按 tag 取序号(YAML 端口名支持 "TAG:index:name" 三段式);无则返回 LAMFLOW_INVALID_ID */
size_t lamflow_contract_input_id(const LamFlowContract*, const char* tag, size_t index);
size_t lamflow_contract_output_id(const LamFlowContract*, const char* tag, size_t index);
const char* lamflow_contract_input_name(const LamFlowContract*, size_t idx);
const char* lamflow_contract_output_name(const LamFlowContract*, size_t idx);
size_t lamflow_contract_input_index(const LamFlowContract*, const char* name);
size_t lamflow_contract_output_index(const LamFlowContract*, const char* name);
void lamflow_contract_input_set_any(LamFlowContract*, size_t idx);
void lamflow_contract_input_set_type(LamFlowContract*, size_t idx, uint64_t type_id);
void lamflow_contract_output_set_any(LamFlowContract*, size_t idx);
void lamflow_contract_output_set_type(LamFlowContract*, size_t idx, uint64_t type_id);
/* GetContract 蹦床捕获异常后调用；首个错误获胜，建图立即失败。 */
void lamflow_contract_set_error(LamFlowContract*, const char* message);

/* 声明本算子**必需**的 side packet。宿主若未注入,init 阶段即报错并指出缺哪个名字 ——
 * 而不是留到 initialize 里由算子自己查、或运行时才发现拿到空包。 */
void lamflow_contract_require_side_packet(LamFlowContract*, const char* name);

/* ---------- 端口的命名与定位 ----------
 * 有**两套不同的标识符**,分工明确,别混用:
 *
 *  ① 端口名(name)—— 属于**图**,用来连接。
 *     上游节点的某个 output_ports 名与下游节点的某个 input_ports 名相同,二者即连成一条边。
 *     整张图中每个名字**只能有一个生产者**(否则 init 报错)。算子一般不关心这个名字。
 *
 *  ② 标签(tag)—— 属于**算子**,用来表达「我的哪个口是什么语义」。
 *     算子用 tag 定位端口,从而**不依赖 YAML 的书写顺序**,也不会因为改了边名而出错。
 *
 * 端口声明语法(YAML 的 input_ports / output_ports 元素):
 *
 *     "name"                无 tag(归入空 tag ""),index 按同 tag 内出现次序自动编号
 *     "TAG:name"            有 tag,index 自动 = 该 tag 下的第几个
 *     "TAG:index:name"      有 tag,index 显式指定
 *
 *   例:input_ports: ["VIDEO:frames", "AUDIO:pcm", "MASK:0:m0", "MASK:1:m1"]
 *       算子里:cc.InputId("VIDEO")   -> 0
 *               cc.InputId("MASK", 1) -> 3
 *
 * 规则:
 *   - tag 约定大写字母 / 数字 / 下划线,不含 ':';空 tag 表示「无标签」。
 *   - 同一算子、同一 tag 下的 index 必须从 0 连续,不得重复(否则 init 报错)。
 *   - **扁平序号 = YAML 里的声明顺序**(第 0 个声明即序号 0)。
 *     即 lamflow_ctx_input(ctx, 0) 取的就是 input_ports 里写的第一个口 —— 直观、无意外。
 *
 * 三种定位方式,按需选用:
 *     lamflow_ctx_input_id(ctx, "VIDEO", 0)   按 tag(**推荐**:语义稳定)
 *     lamflow_ctx_input_index(ctx, "frames")  按边名(通用/路由类算子偶尔需要)
 *     直接用序号 0,1,2…                    最省事,但依赖声明顺序
 * 查不到时返回 LAMFLOW_INVALID_ID。 */

/* ---------- Context:算子在 initialize/begin_run/process/end_run/shutdown 内读写 ---------- */
size_t lamflow_ctx_num_inputs(const LamFlowContext*);
size_t lamflow_ctx_num_outputs(const LamFlowContext*);
/* 按 tag 取序号,避免依赖 YAML 书写顺序;无则 LAMFLOW_INVALID_ID */
size_t lamflow_ctx_input_id(const LamFlowContext*, const char* tag, size_t index);
size_t lamflow_ctx_output_id(const LamFlowContext*, const char* tag, size_t index);
const char* lamflow_ctx_input_name(const LamFlowContext*, size_t idx);  /* 生命周期随 graph */
const char* lamflow_ctx_output_name(const LamFlowContext*, size_t idx);
/* 按**边名**取序号(与 by-tag 互补);查不到返回 LAMFLOW_INVALID_ID */
size_t lamflow_ctx_input_index(const LamFlowContext*, const char* name);
size_t lamflow_ctx_output_index(const LamFlowContext*, const char* name);

/* `batch` 策略下 input_is_empty/input/input_payload 均只查看第 0 项;其他项须用 input_at。 */
bool lamflow_ctx_input_is_empty(const LamFlowContext*, size_t in_idx);
/* 该输入口是否已终结:上游已关闭且队列已排空 —— 即「再也不会有数据了」。
 * 与 is_empty 的区别:is_empty 只说此刻没有,is_done 说的是永远不会再有。 */
bool lamflow_ctx_input_is_done(const LamFlowContext*, size_t in_idx);
LamFlowPacket lamflow_ctx_input(const LamFlowContext*, size_t in_idx); /* 借用第 0 项,勿 drop;需移交先 clone */
/* 本次调用某输入口的包数:单包策略恒 0/1;`batch` 策略为该批实际大小。 */
size_t lamflow_ctx_input_count(const LamFlowContext*, size_t in_idx);
/* 借用某输入口的第 k 个包(语义同 lamflow_ctx_input)。`batch` 策略下配合 input_count 遍历一批。 */
LamFlowPacket lamflow_ctx_input_at(const LamFlowContext*, size_t in_idx, size_t k); /* 借用,勿 drop;需移交先 clone */
/* 快路径:只要第 0 项的数据指针,省去按值返回整个结构体 */
const void* lamflow_ctx_input_payload(const LamFlowContext*, size_t in_idx);
int64_t lamflow_ctx_input_timestamp(const LamFlowContext*);

/* **取走**输入包:所有权移交调用方,该项从批次移除。
 * `batch` 策略下 take_input 只取第 0 项;其他项须用 take_input_at。
 * 这是 CoW 省拷贝路径的关键一步 —— 上下文不再持有引用,独占时 make_mutable 才能零拷贝。
 * 取走后须 emit/send 或 lamflow_packet_drop。对空槽/越界项调用返回空包。 */
LamFlowPacket lamflow_ctx_take_input(LamFlowContext*, size_t in_idx);
/* 取走第 k 项;剩余项保持原相对顺序。调用方负责 emit/send 或 drop 返回的包。 */
LamFlowPacket lamflow_ctx_take_input_at(LamFlowContext*, size_t in_idx, size_t k);

/* emit/forward 失败会使本次 initialize/begin_run/process/end_run 调用失败，即使回调返回 OK；
 * 本次暂存的输出将被丢弃；process 失败按节点错误策略处理。 */
/* Unset timestamps inherit the activation timestamp. The result must be a legal
 * stream timestamp; EndRun outputs require an explicit timestamp (activation is Done).
 * Invalid output timestamps fail the callback, even if it returns OK. */
void lamflow_ctx_emit(LamFlowContext*, size_t out_idx, LamFlowPacket pkt);   /* 移交所有权;借用包须先 clone */
/* `batch` 策略下 forward 只转发第 0 项;其他项须用 forward_at。 */
void lamflow_ctx_forward(LamFlowContext*, size_t in_idx, size_t out_idx); /* 直通第 0 项,复用同一 payload */
/* 直通第 k 项;空槽/越界项按 output failure 处理并使回调失败。 */
void lamflow_ctx_forward_at(LamFlowContext*, size_t in_idx, size_t k, size_t out_idx);
/* 设置本输出口的下一时间戳边界。合法范围为 PRE_STREAM..ONE_OVER_POST_STREAM;
 * UNSET/UNSTARTED 不表示流进展,DONE 只保留给端口实际关闭。边界不得早于本次已暂存的数据,
 * 已设置边界后也不得再 emit 更早的数据。重复或更低的边界若不与暂存数据矛盾则被忽略;
 * 引擎同样忽略不推进已发布边界的请求。非法调用使本次回调失败,即使回调返回 OK。 */
void lamflow_ctx_set_next_ts_bound(LamFlowContext*, size_t out_idx, int64_t bound);

/* ---------- 算子的自我信息、日志与错误 ----------
 * 算子是用户代码的主体,必须能报告「我是谁、发生了什么」。 */

/* 本节点在图中的名字(YAML 的 name,未写则由 kernel 名派生并去重)与算子类型名。
 * 生命周期随 graph。日志与错误消息里应带上它。 */
const char* lamflow_ctx_node_name(const LamFlowContext*);
const char* lamflow_ctx_kernel_name(const LamFlowContext*);

/* 算子打日志 —— 走引擎的日志回调,不抢 stdout。引擎会自动加上节点名前缀。 */
void lamflow_ctx_log(const LamFlowContext*, LamFlowLogLevel level, const char* msg);

/* 设置本次失败的原因文本,然后从 initialize/begin_run/process/end_run/shutdown 返回非 0 状态码。
 * 引擎会把它并入图级错误(可由宿主的 lamflow_graph_last_error 读到),并自动加节点名前缀。
 * 不调用本函数也能失败,但宿主就只剩一个错误码、无从诊断。 */
void lamflow_ctx_set_error(const LamFlowContext*, const char* msg);

/* 算子自报计数器(累加,按名字聚合到图上)。用于「处理了多少帧 / 命中多少次缓存」
 * 这类业务指标,宿主经 lamflow_graph_counter_value 读取。名字建议加节点名前缀以免撞车。 */
void lamflow_ctx_counter_add(const LamFlowContext*, const char* name, int64_t delta);

/* 源算子(0 输入口的生成型算子)自报「已产完」。调用后引擎不再触发本节点的 process,
 * 并关闭其输出边(下游据此收流),图随之正常终止。仅对源节点有意义。 */
void lamflow_ctx_source_done(const LamFlowContext*);
/* 源算子协作式让出 worker，并在 delay_ms 后再次触发 process。 */
void lamflow_ctx_source_yield(const LamFlowContext*, uint64_t delay_ms);
/* 协作式流式续跑(非源节点且 max_in_flight == 1): 立即把本次暂存输出刷给下游,
 * 并在保留当前输入槽的情况下再次调度本节点的 process(适合 1-to-N token/块流式生成)。 */
void lamflow_ctx_request_continue(const LamFlowContext*);
/* 当前协作式流式续跑的 0-based 步数(首次调用为 0,每次续跑递增 1)。 */
uint64_t lamflow_ctx_continuation_step(const LamFlowContext*);

/* ---------- 终止种类 ----------
 * 算子在 end_run/shutdown 里据此决定是否写出结果 / 提交事务 / 落盘。 */
typedef enum {
  LAMFLOW_TERMINATION_KIND_NORMAL = 0,
  LAMFLOW_TERMINATION_KIND_ERROR = 1,
  LAMFLOW_TERMINATION_KIND_CANCELLED = 2,
} LamFlowTerminationKind;
LamFlowTerminationKind lamflow_ctx_termination_kind(const LamFlowContext*);

/* ---------- 算子参数(node options)----------
 * YAML:
 *     - name: "det"
 *       kernel: "Detector"
 *       options:
 *         threshold: 0.5
 *         model: "a.onnx"
 *         mean: [0.485, 0.456, 0.406]     # 数组
 *         roi:  { x: 10, y: 20 }          # 嵌套
 *
 * 三种读法,按需选用:
 *   1) 标量 accessor —— 算子侧零依赖,最常用。支持**点号路径**访问嵌套:
 *          lamflow_ctx_option_f64(ctx, "threshold", 0.3)
 *          lamflow_ctx_option_i64(ctx, "roi.x", 0)
 *   2) 数组 accessor —— 归一化均值、anchor 尺寸、类别名这类常见配置。
 *   3) lamflow_ctx_options_json —— 任意复杂结构,自行解析。
 *
 * 带 def 的 accessor 在「key 不存在」或「类型不符」时返回 def(不报错)。
 * ⚠ 这意味着**把 key 名字拼错会静默走默认值**,配置错误被掩盖。因此对算子而言
 *   必不可少的参数,请用下面的 lamflow_ctx_require_* —— 缺失或类型不符即返回错误,
 *   算子在 initialize 里直接失败,配置问题当场暴露而不是留到跑歪。 */
bool lamflow_ctx_has_option(const LamFlowContext*, const char* key);

int64_t lamflow_ctx_option_i64(const LamFlowContext*, const char* key, int64_t def);
double lamflow_ctx_option_f64(const LamFlowContext*, const char* key, double def);
bool lamflow_ctx_option_bool(const LamFlowContext*, const char* key, bool def);
/* 返回值生命周期随 graph;key 不存在则原样返回 def(不拷贝) */
const char* lamflow_ctx_option_str(const LamFlowContext*, const char* key, const char* def);

/* 必需参数:out 为 NULL、key 缺失 / 类型不符 → LAMFLOW_ERR_INVALID_ARG,
 * 并置 lamflow_last_error 说明原因。 */
LamFlowStatus lamflow_ctx_require_option_i64(const LamFlowContext*, const char* key, int64_t* out);
LamFlowStatus lamflow_ctx_require_option_f64(const LamFlowContext*, const char* key, double* out);
LamFlowStatus lamflow_ctx_require_option_bool(const LamFlowContext*, const char* key, bool* out);
LamFlowStatus lamflow_ctx_require_option_str(const LamFlowContext*, const char* key, const char** out);

/* 数组:返回元素个数;out 可为 NULL 仅查长度。实际写入 min(个数, cap) 个元素。
 * key 不存在或不是数组 → 返回 0。 */
size_t lamflow_ctx_option_count(const LamFlowContext*, const char* key);
size_t lamflow_ctx_option_i64_array(const LamFlowContext*, const char* key, int64_t* out, size_t cap);
size_t lamflow_ctx_option_f64_array(const LamFlowContext*, const char* key, double* out, size_t cap);
/* 字符串数组:out[i] 指向引擎持有的字符串,生命周期随 graph */
size_t lamflow_ctx_option_str_array(const LamFlowContext*, const char* key, const char** out, size_t cap);

/* 整个 options 子树的 JSON;无 options 时返回 "{}"。生命周期随当前回调。 */
const char* lamflow_ctx_options_json(const LamFlowContext*);
/* 当前生效的 options 版本号(初始配置为 0,每次成功提交 live update 严格单调递增)。 */
uint64_t lamflow_ctx_options_version(const LamFlowContext*);

/* ---------- 执行器与算子的归属 ----------
 * 图在 YAML 里定义**命名执行器**,节点按名字选择在哪个执行器上跑:
 *
 *   executors:
 *     - name: "cpu"                 # 名字供节点引用
 *       type: "ThreadPoolExecutor"
 *       num_threads: 4
 *     - name: "io"
 *       type: "ThreadPoolExecutor"
 *       num_threads: 1
 *   nodes:
 *     - name: "decode"
 *       kernel: "Decoder"
 *       executor: "io"              # 跑在 io 池
 *     - name: "detect"
 *       kernel: "Detector"
 *       executor: "cpu"             # 跑在 cpu 池
 *     - name: "draw"
 *       kernel: "Overlay"
 *                                   # 未指定 → 跑在**默认执行器**
 *
 * 执行器类型(`type`)目前两种:
 *   - "ThreadPoolExecutor"(默认,type 留空也算它)—— 自有 worker 线程,真并发;
 *   - "DelegatingExecutor" —— **不拥有任何线程**,把就绪节点交还**宿主线程**跑。
 *     num_threads / affinity / priority 对它没有意义,写了会报错而非静默忽略。
 *
 * 默认(节点未写 executor)= **默认执行器**,它是一个按 CPU 核数开线程的线程池。
 *   - 它**完全由引擎持有**,名字是 "default"(于是 DOT 标 @default、线程名 default-0,
 *     和别的执行器完全同构),恒在下标 0。节点侧 executor 留空即归它。
 *   - **不可配**:不绑核、不设实时优先级,YAML 里碰不到它。executors 里写的一律是**宿主
 *     自己的**执行器,必须有名字,且 "default" 是**保留名** —— 声明它会报错。
 *   - ⚠ 代价:默认执行**不是零并发**、执行顺序不确定,且 Python 算子会抢 GIL。
 *
 * 想控制线程数 / 绑核 / 优先级,或想要宿主线程语义 —— 都是「自己声明一个,把节点指过去」:
 *
 *       executors:
 *         - { name: "cpu",  type: "ThreadPoolExecutor", num_threads: 4 }
 *         - { name: "host", type: "DelegatingExecutor" }   # 零并发、顺序确定、免 GIL 争抢
 *       nodes:
 *         - { name: "detect", kernel: "Detector", executor: "cpu"  }
 *         - { name: "draw",   kernel: "Overlay",  executor: "host" }
 *
 * ⚠ 委托任务的执行时机:引擎不能凭空占用宿主线程,只能在宿主**进入引擎**时借用它。
 *   因此挂在 DelegatingExecutor 上的节点,其任务在宿主调用下列**阻塞接口**期间被抽取执行:
 *       lamflow_graph_wait_done / _timeout
 *       lamflow_graph_wait_until_idle / _timeout
 *       lamflow_poller_next_status / _timeout
 *       lamflow_input_send(阻塞等待空位时)
 *   若宿主只 send 而从不调用上述任一接口,委托执行器上的节点将**不会推进**。
 *   事件循环宿主应安装 lamflow_graph_set_wakeup_callback:收到通知后在事件循环线程
 *   反复调用 lamflow_graph_pump_step,直到返回 false。
 *   反之,这些接口在等待期间一律会抽取并执行委托任务,故不会因此死锁。
 *
 * 源节点(0 输入)**不能**挂委托执行器:用户 process 仍可能阻塞并独占宿主线程、
 *   拖垮全图(init 阶段报错)。线程池 Source 应用 source_yield/rate 协作等待。
 *
 * 节点引用了未定义的 executor 名字 → init 阶段报错(见 lamflow_graph_init_from_yaml)。 */

/* ---------- Side packet:常量输入 ----------
 * 整个 run 期间不变的**任意对象** —— 已加载的模型句柄、标定矩阵、查找表、
 * 词表、外部资源上下文等。与 node options 的分工:
 *   options      = YAML 里的标量 / JSON,描述**配置**;
 *   side packet  = 宿主在运行前注入的**对象**,可以是任意 payload(含自定义类型)。
 * 没有 side packet 就无法把「一个已经初始化好的模型」交给算子 —— options 做不到。
 *
 * 必须在第一次成功 Initialize 之前设置(之后返回 LAMFLOW_ERR_STATE)。
 * 调用即消费 pkt 的所有权,**无论返回 OK 或错误**,调用方都不得再 drop。
 * 借用的 input / observer / side_packet 包不得直接传入;须先 lamflow_packet_clone 并移交克隆。
 * 设置成功后引擎持有到 graph 释放;初始化后禁止插入或替换,reset 后仍保持冻结。
 * 初始化前同名重复设置以最后一次为准;被替换的旧 pkt 在释放内部锁后销毁。
 * Graph 与 KernelRunner 的 Context::reset 都会保留 side packet,因此 shutdown 回调内仍可读取。 */
LamFlowStatus lamflow_graph_set_side_packet(LamFlowGraph*, const char* name, LamFlowPacket pkt);

/* 算子在 initialize/begin_run/process/end_run/shutdown 内按名字读取(**借用**,不得 drop;需移交先 clone)。
 * 名字不存在时返回空包,可用 lamflow_ctx_has_side_packet 先判断。 */
LamFlowPacket lamflow_ctx_side_packet(const LamFlowContext*, const char* name);
bool lamflow_ctx_has_side_packet(const LamFlowContext*, const char* name);

/* ---------- 图:构造与启动 ---------- */
LamFlowGraph* lamflow_graph_new(void); /* 失败返回 NULL(见 lamflow_last_error)*/
/* 解析 + 校验 + 建图。校验项(任一不通过即返回错误,并可由 lamflow_last_error 取原因):
 *   - 端口名引用不到上游生产者;
 *   - 同一端口名有多个生产者;
 *   - 图输入口与某节点的输出口同名;
 *   - 拓扑成环但没有用 back_edges 标记反馈输入;
 *   - 节点的 executor 名未在 executors 中定义;
 *   - 零输入口节点挂到 DelegatingExecutor;
 *   - max_in_flight > 1 但所属执行器不足两个工作线程;
 *   - 通过安全 Rust adapter 注册的 kernel 配置 max_in_flight > 1(其回调使用 &mut self,
 *     多个 in-flight 槽会共享同一实例;当前必须保持 max_in_flight: 1);
 *   - 用到本版本尚未实现的字段 → LAMFLOW_ERR_UNSUPPORTED。
 * 最后一条尤其重要:**宁可报错也不静默忽略** —— 否则用户以为开了并行,实际没有。 */
LamFlowStatus lamflow_graph_init_from_yaml(LamFlowGraph*, const char* yaml);
/* 同上,从文件读取(读文件失败亦返回错误并置 lamflow_last_error)。 */
LamFlowStatus lamflow_graph_init_from_yaml_file(LamFlowGraph*, const char* path);
LamFlowStatus lamflow_graph_start(LamFlowGraph*);

/* ---------- 零停机运行时参数热更新(Runtime Control Plane)----------
 * 允许宿主在图运行期间(或启动前)动态修改节点 options 或 route 节点路由规则,无需重建图。
 *   - LAMFLOW_OPTIONS_MERGE_PATCH (0): RFC 7396 JSON Merge Patch(对象递归合并,null 删除键)
 *   - LAMFLOW_OPTIONS_REPLACE (1):     整棵 options 子树替换为给定 JSON 对象
 *   - effective_ts == LAMFLOW_TS_UNSET: 立即对下一次调度的调用生效
 *   - effective_ts in [LAMFLOW_TS_PRE_STREAM, LAMFLOW_TS_POST_STREAM]: 定时生效,仅对
 *     input_timestamp >= effective_ts 的调用生效(不得 <= 该节点已认领的最新时间戳)。
 * 对 block 节点内部阶段可使用 "<block_name>/<stage_name>" 寻址。非阻塞,不持锁调算子回调。 */
#define LAMFLOW_OPTIONS_MERGE_PATCH 0u
#define LAMFLOW_OPTIONS_REPLACE 1u

LamFlowStatus lamflow_graph_update_node_options(
    LamFlowGraph*, const char* node, const char* options_json);
LamFlowStatus lamflow_graph_update_node_options_ex(
    LamFlowGraph*, const char* node, const char* options_json,
    uint32_t mode, int64_t effective_ts, uint64_t* version_out);
/* 读取节点当前已生效的 options JSON 与版本号(json_out 为线程局部借用字符串,有效至下一次
 * 本线程返回字符串类 API 调用;version_out 可为 NULL)。 */
LamFlowStatus lamflow_graph_node_options_json(
    LamFlowGraph*, const char* node, const char** json_out, uint64_t* version_out);

/* 复位已结束的图,使其可再次 start —— **保留已 Initialize 的算子实例**(省掉每会话
 * 重建图 + 重跑模型初始化),但每个新 run 都会重新 BeginRun。图须处于 Terminated
 * 且静止(通常先 lamflow_graph_wait_done),否则返回 LAMFLOW_ERR_STATE。
 * 复位先关闭并排空旧 run 的外部操作准入,再清空队列/统计/时间戳状态;已注入并冻结的
 * side packet 与已注册的 poller/observer 保留 —— 宿主可复用同一 poller 句柄取下一轮输出。 */
LamFlowStatus lamflow_graph_reset(LamFlowGraph*);
/* 释放图句柄:未结束时先 cancel + wait;正常完成状态保留。
 * 可与其他图 API 调用并发:释放会拒绝之后的新调用,并等待已进入的调用返回后才完成关停;
 * 若某个调用阻塞在内核回调中,free 也会等待该回调返回。等待期间不持有图槽注册表或图槽锁。
 * 句柄是 opaque token,不要解引用;free 后不得再发起新操作(会返回默认值/无效句柄错误)。 */
void lamflow_graph_free(LamFlowGraph*);

/* ---------- 图输入 ----------
 * 句柄式为热路径推荐用法(免去每包按名字查表);句柄由调用方拥有,须用
 * lamflow_input_free 释放。lamflow_graph_free 不会自动归还已创建的输入句柄。
 * ---- 背压策略(重要)----
 * 图输入口可由全局包数水位限流;内部边可由节点 input_queues.packets 限流。
 *   - max_queue_size(默认 100)**只是软水位**,对图输入口与内部边一视同仁:
 *     仅告警(指数退避)+ 可用 lamflow_graph_queue_depth 观测,**不阻塞任何人**。
 *   - 全局硬机制是**包数水位** max_queued_packets,它把压力
 *     转化为**图输入口**背压:满时 lamflow_input_send 等排水,lamflow_input_try_send
 *     立即返回 LAMFLOW_ERR_WOULD_BLOCK。默认 0 = 不限。
 *   - 内部边可用 input_queues (overflow: block) 做无损协作式背压;
 *     任意普通正向输入口(含图输入口)可用 input_queues (overflow: drop_oldest /
 *     drop_newest / latest) 做有损有界队列。
 *
 * 为什么内部边不设硬上界:否则「扇出后再汇合」的合法 DAG 会死锁 ——
 *      A ─┬─► B(慢) ─┐
 *         └─► C(快) ─┴─► D
 *   C 迅速填满 D 的输入队列而阻塞,D 却要等 B 那一路才能消费,B 又等 A 推进,
 *   A 已阻塞在 C 上 —— 循环等待,且不需要环形拓扑就会发生。
 *   因此内部无损背压不会阻塞 worker:生产者保留 staging 后让出线程,下游出队后恢复。 */
LamFlowInput* lamflow_graph_input(LamFlowGraph*, const char* port);
/* send / try_send 调用即消费 pkt 的所有权,**无论返回 OK、WOULD_BLOCK、CLOSED
 * 或其它错误**,调用方都不得再 drop。失败表示包未进入图,但其引用已由本次调用释放。
 * 借用的 input / observer / side_packet 包不得直接传入;须先 lamflow_packet_clone 并移交克隆。 */
/* Concurrent sends on one input are serialized through dispatch. try_send returns
 * WOULD_BLOCK while another thread dispatches on that input. Same-input sends
 * reentered from its dispatch callback return ERR_STATE. close waits for the active
 * dispatch, or defers closure until dispatch finishes when called by that callback. */
LamFlowStatus lamflow_input_send(LamFlowInput*, LamFlowPacket pkt);
LamFlowStatus lamflow_input_try_send(LamFlowInput*, LamFlowPacket pkt);
void lamflow_input_close(LamFlowInput*);
/* 归还输入句柄。句柄由调用方拥有,持有一份对引擎的引用 —— 即使先 lamflow_graph_free
 * 了图,句柄仍安全(之后再用只会返回「图已结束」错误,不会 use-after-free)。
 * 不释放会泄漏引擎(句柄的引用一直撑着)。可传 NULL。 */
void lamflow_input_free(LamFlowInput*);
/* 便捷式(内部查表),所有权语义同 lamflow_input_send:无论成败都消费 pkt。
 * 借用的 input / observer / side_packet 包不得直接传入;须先 lamflow_packet_clone 并移交克隆。 */
LamFlowStatus lamflow_graph_add_packet(LamFlowGraph*, const char* port, LamFlowPacket pkt);
LamFlowStatus lamflow_graph_close_input(LamFlowGraph*, const char* port);
void lamflow_graph_close_all_inputs(LamFlowGraph*);

/* ---------- 图输出:poller(拉)或 observer(推)---------- */
LamFlowPoller* lamflow_graph_add_poller(LamFlowGraph*, const char* port);
/* 变体:observe_timestamp_bounds=true 时,除数据包外还会收到「时间戳边界推进」
 * 产生的**空包**(payload==NULL,仅带时间戳)—— 下游据此知道「该时刻之前不会再有数据」。
 * 边界单调递增；关闭时最终收到 timestamp=LAMFLOW_TS_DONE。默认 false。 */
LamFlowPoller* lamflow_graph_add_poller_ex(LamFlowGraph*, const char* port, bool observe_timestamp_bounds);
/* 有界 Poller。capacity 必须 >= 1。
 * DROP_OLDEST / DROP_NEWEST / LATEST 有损且**永不阻塞生产线程** —— 单线程宿主请用这三种。
 * BLOCK 无损,但**要求宿主在另一个线程里持续排水**:它是在派发路径内部原地等的,而派发
 * 可能就跑在宿主自己的线程上(委托执行器 / send 直接派发)。那时宿主既是生产者又是唯一
 * 消费者 —— 卡住就永远走不到 lamflow_poller_next_status,wait_done 也永不返回。
 * 故 BLOCK 带**5 秒等待上界**(经 C ABI 创建时不可改):到点仍无进展则记录图错误并放弃该包,
 * wait_done / wait_until_idle 会返回该错误 —— 宁可响亮失败,不可静默挂死。 */
#define LAMFLOW_POLLER_BLOCK 0
#define LAMFLOW_POLLER_DROP_OLDEST 1
#define LAMFLOW_POLLER_DROP_NEWEST 2
#define LAMFLOW_POLLER_LATEST 3
LamFlowPoller* lamflow_graph_add_poller_bounded(
    LamFlowGraph*, const char* port, size_t capacity, int overflow_policy);
/* 以下三个接收函数的 out 必须非 NULL,且必须为空:payload == NULL、owner == NULL、
 * drop_fn == NULL。timestamp / type_id 可保留任意值。
 * out == NULL 或非空时返回 LAMFLOW_ERR_INVALID_ARG,且不会等待、出队、丢弃任何包,
 * 也不会修改或释放 out。仅 LAMFLOW_OK 时写入并转移包所有权;其它返回码不修改 out。 */
/* 阻塞取下一包。输入仍开放时，图暂时空闲不会结束等待:
 *   LAMFLOW_OK = 写入一个包;
 *   LAMFLOW_ERR_CLOSED = poller 正常结束且队列为空;
 *   LAMFLOW_ERR_CANCELLED = 图被取消且队列为空;
 *   其它错误 = 图失败或句柄无效。 */
LamFlowStatus lamflow_poller_next_status(LamFlowPoller*, LamFlowPacket* out);
/* 非阻塞取下一包:
 *   LAMFLOW_OK = 写入一个包;
 *   LAMFLOW_ERR_WOULD_BLOCK = 当前暂无包,图仍在运行;
 *   LAMFLOW_ERR_CLOSED = 此 poller 正常结束且队列为空;
 *   LAMFLOW_ERR_CANCELLED = 图被取消且队列为空;
 *   其它错误 = 图失败或句柄无效。 */
LamFlowStatus lamflow_poller_try_next_status(LamFlowPoller*, LamFlowPacket* out);
/* 带超时:LAMFLOW_OK / LAMFLOW_ERR_TIMEOUT / LAMFLOW_ERR_CLOSED，
 * 图取消或失败时返回相应错误码。
 * 仅返回 LAMFLOW_OK 时写入 out；其它返回码不会转移包所有权。 */
LamFlowStatus lamflow_poller_next_timeout(LamFlowPoller*, LamFlowPacket* out, int64_t timeout_ms);
uint64_t lamflow_poller_dropped_count(LamFlowPoller*);
/* 归还 poller 句柄。与 lamflow_input_free 同理:调用方拥有,持一份对引擎的引用,
 * 图 free 后仍安全。释放会注销该订阅、丢弃并扣减其剩余队列,并唤醒可能阻塞在
 * bounded BLOCK poller 上的生产者。不释放会泄漏引擎。可传 NULL。 */
void lamflow_poller_free(LamFlowPoller*);

/* ---------- 单算子测试驱动 ----------
 * 不解析 Graph YAML、不启动 executor。显式生命周期与 Graph 相同:initialize 每实例至多一次,
 * begin_run/end_run 每 run 一次;一旦尝试 initialize(即使回调失败),最终 shutdown 恰好一次。
 * 若在 initialize 前因缺少必需 side packet 而失败,或直接 free/drop,则不调用 shutdown;
 * destroy 仍会执行。调用方必须在外部串行化同一个 LamFlowKernelRunner* 上的所有操作,且不得让
 * 任何操作与 lamflow_kernel_runner_free() 并发;本接口不提供内部同步或并发 use/free 安全性。 */
LamFlowKernelRunner* lamflow_kernel_runner_new(
    const char* kernel, size_t input_ports, size_t output_ports);
void lamflow_kernel_runner_free(LamFlowKernelRunner*);
LamFlowStatus lamflow_kernel_runner_set_options_json(
    LamFlowKernelRunner*, const char* options_json);
/* 在 Initialize 前或运行期间热更新选项(Initialize 后同步触发 on_options_updated,失败则回滚)。 */
LamFlowStatus lamflow_kernel_runner_update_options_json(
    LamFlowKernelRunner*, const char* options_json, uint32_t mode, uint64_t* version_out);
uint64_t lamflow_kernel_runner_options_version(LamFlowKernelRunner*);
/* 调用即消费 packet 所有权，无论返回成功或错误（包括 runner 为 NULL 或 name 无效）。
 * 借用的 input / observer / side_packet 包不得直接传入;须先 lamflow_packet_clone 并移交克隆。
 * shutdown 后返回 LAMFLOW_ERR_STATE。替换的旧 pkt 和被拒绝的 pkt 都在释放内部借用后销毁，
 * 因此其 drop/release 回调可以重入同一个 runner 句柄。 */
LamFlowStatus lamflow_kernel_runner_set_side_packet(
    LamFlowKernelRunner*, const char* name, LamFlowPacket packet);
LamFlowStatus lamflow_kernel_runner_initialize(LamFlowKernelRunner*);
LamFlowStatus lamflow_kernel_runner_begin_run(LamFlowKernelRunner*);
/* 调用即消费 packet 所有权，无论返回成功或错误。shutdown 后返回 LAMFLOW_ERR_STATE。
 * 借用的 input / observer / side_packet 包不得直接传入;须先 lamflow_packet_clone 并移交克隆。 */
LamFlowStatus lamflow_kernel_runner_add_input(
    LamFlowKernelRunner*, size_t port, LamFlowPacket packet);
/* 运行一次 process，使用 timestamp 作为本次调用的 input_timestamp。输入数量必须与构造时
 * 的 input_ports 完全一致;数量不符时返回 LAMFLOW_ERR_INVALID_ARG,且不会触发 initialize/begin_run。
 * timestamp 以及每个非空输入包的有效 timestamp 都必须是 PreStream..=PostStream(含端点):
 * UNSET 包继承调用 timestamp,显式合法 timestamp 原样保留,空包也参与校验。非法值返回
 * LAMFLOW_ERR_INVALID_ARG,不调用 Process 并释放本次输入;不要求单调递增。
 * 本次 Process 消费的所有 staged 输入及失败丢弃的暂存输出都在释放内部可变借用后销毁
 * （包括校验、隐式 initialize/begin_run 和 Process/输出契约失败），
 * 因此其 drop/release 回调可以重入同一个 runner 句柄。 */
LamFlowStatus lamflow_kernel_runner_process(LamFlowKernelRunner*, int64_t timestamp);
/* 返回上一次 process / continue_process 是否请求了协作式流式续跑。 */
bool lamflow_kernel_runner_wants_continue(LamFlowKernelRunner*);
/* 在保留当前输入的情况下执行协作式流式续跑的下一步;若当前未请求续跑则返回 LAMFLOW_ERR_STATE。 */
LamFlowStatus lamflow_kernel_runner_continue_process(LamFlowKernelRunner*);
/* 非阻塞读取 initialize/begin_run/process/end_run 产生的输出;暂无输出返回 LAMFLOW_ERR_WOULD_BLOCK。
 * 输出按回调顺序排队并可跨 run 边界保留;shutdown 暂存的输出被丢弃。
 * out 必须非 NULL,且必须指向已初始化的结构空包(payload / owner 为 NULL 且 drop_fn 为空,
 * 例如 LamFlowPacket out = {0};timestamp / type_id 可保留任意值)。
 * out == NULL 或非空时返回 LAMFLOW_ERR_INVALID_ARG,不修改或释放 out 中的旧包,
 * 也不消费 packet。 */
LamFlowStatus lamflow_kernel_runner_try_next(
    LamFlowKernelRunner*, size_t port, LamFlowPacket* out);
LamFlowStatus lamflow_kernel_runner_end_run(
    LamFlowKernelRunner*, uint32_t kind, const char* error);
LamFlowStatus lamflow_kernel_runner_shutdown(LamFlowKernelRunner*);

/* initialize and begin_run are idempotent while their phase is active; end_run is idempotent
 * after a run has ended; shutdown is idempotent and is also performed by free/drop.
 * shutdown always clears pending inputs even when no run is active, then closes an active run and
 * invokes Shutdown exactly once if Initialize was attempted. Pending inputs and discarded outputs
 * cleared by initialize, begin_run, end_run, or shutdown are released after the internal mutable
 * borrow ends, so their drop/release callbacks may re-enter the same runner. After shutdown,
 * add_input, set_side_packet, and set_options_json return LAMFLOW_ERR_STATE.
 * shutdown returns KERNEL when cleanup failed; inspect JSON for every failure. It never
 * overwrites the primary termination, and output staged by Shutdown is discarded. */
/* Stable JSON: {"failures":[{"phase","node","kernel","code","error"}]}. The returned string
 * is thread-local and valid until the next response-string call on this thread; copy if needed. */
const char* lamflow_kernel_runner_cleanup_report_json(LamFlowKernelRunner*);
/* Writes kind/error and returns OK; WOULD_BLOCK means no termination has been claimed.
 * Both output pointers must be non-NULL. error is thread-local, borrowed, and empty unless
 * kind is LAMFLOW_TERMINATION_ERROR. */
LamFlowStatus lamflow_kernel_runner_termination(
    LamFlowKernelRunner*, uint32_t* kind_out, const char** error_out);
/* 同一端口上可以同时挂多个 poller 与多个 observer,各自**独立收到一份**
 * (引擎按订阅者数递增引用计数,不复制 payload)。poller_free 可移除 poller;
 * observer 注册后不支持移除。
 *
 * 推模式:回调在工作线程执行,pkt 为**借用**(回调返回后失效;需要留存或移交所有权请先 lamflow_packet_clone,需独立副本再自行深拷贝)。
 * 回调内不得调用 lamflow_graph_* 生命周期函数,否则死锁。
 *
 * 没有 observer 注销接口:reset 保留注册,后续每轮都可能再次回调。因此 cb 的代码
 * (包括其所在动态模块)与 user 指向的存储必须一直有效,直到图**最终释放**:
 * lamflow_graph_free 返回前会停止接纳新 observer 回调,等待已进入的回调返回,再销毁注册。
 * 只有它返回后,调用方才可卸载 cb 所在模块或释放/复用 user 存储。lamflow_graph_shutdown
 * 只做最终 kernel shutdown,不会移除 observer 注册;若要在 shutdown 后回收 cb/user,仍需
 * lamflow_graph_free。保留 Input/Poller 句柄不会延长这段有效期,也不会在最终释放后触发 observer。 */
LamFlowStatus lamflow_graph_observe(LamFlowGraph*, const char* port, void (*cb)(void* user, LamFlowPacket pkt),
                              void* user);
LamFlowStatus lamflow_graph_observe_ex(LamFlowGraph*, const char* port, bool observe_timestamp_bounds,
                                 void (*cb)(void* user, LamFlowPacket pkt), void* user);

/* Shutdown cancels/drains the active run, invokes EndRun obligations, then Shutdown once per
 * attempted Initialize in reverse order. Returns OK on success, LAMFLOW_ERR_KERNEL when the
 * cleanup report contains failures (setting lamflow_last_error() to the first cleanup failure
 * while lamflow_graph_cleanup_report_json() retains every failure), or the lifecycle error code
 * when shutdown itself cannot proceed (with details in lamflow_last_error()). Concurrent
 * use/free of the same raw handle is caller misuse; Input/Poller handles retain Graph
 * resources. */
LamFlowStatus lamflow_graph_shutdown(LamFlowGraph*);
/* Same thread-local JSON ownership rule as the runner report. */
const char* lamflow_graph_cleanup_report_json(LamFlowGraph*);
/* Same output/ownership rules as lamflow_kernel_runner_termination. The first claimed
 * Normal/Error/Cancelled termination is immutable for the run, including zero-node graphs. */
LamFlowStatus lamflow_graph_termination(
    LamFlowGraph*, uint32_t* kind_out, const char** error_out);

/* ---------- 终止 ----------
 * cancel 的确切语义(**不是抢占**):停止调度新任务、丢弃在途包、唤醒所有等待者;
 * 已经在执行中的算子回调**不会被中断**,会自然跑完。因此 cancel 返回后可能仍有
 * 一个算子在跑,须 wait_done 才能确认全部静止。若 Cancelled 是首个终止声明,
 * wait_done 返回 LAMFLOW_ERR_CANCELLED;已经声明的 Normal/Error 不会被迟到取消改写。 */
void lamflow_graph_cancel(LamFlowGraph*);

/* 等待图跑完(所有输入已关闭且排空)。返回该轮首个不可变终止声明:
 * Normal 为 OK,Error 为首个主错误,Cancelled 为 LAMFLOW_ERR_CANCELLED。 */
LamFlowStatus lamflow_graph_wait_done(LamFlowGraph*);
/* 带超时版本。算子逻辑有误(该产出未产出)会让图静止而非结束,
 * 无超时的等待就是永久挂起且无从诊断 —— 生产代码建议一律用本函数。
 * 返回 LAMFLOW_OK / LAMFLOW_ERR_TIMEOUT / 首个错误。 */
LamFlowStatus lamflow_graph_wait_done_timeout(LamFlowGraph*, int64_t timeout_ms);

/* 等待「当前在途的包都处理完」,但**不结束图** —— 输入口仍开着,可继续送包。
 * 适用于「送一批 → 等这批处理完 → 再送下一批」的批处理模式。
 * 注意:idle 只表示此刻无待处理任务;若别的线程仍在送包,返回后可能立刻又变忙。 */
LamFlowStatus lamflow_graph_wait_until_idle(LamFlowGraph*);
LamFlowStatus lamflow_graph_wait_until_idle_timeout(LamFlowGraph*, int64_t timeout_ms);

/* 在当前宿主线程执行至多一个 DelegatingExecutor 宿主回调,或推进一次关流。
 * 宿主回调是一个 Process 或一次 EndRun 尝试;两者共用图级串行令牌。
 * 事件循环型宿主可反复调用它主动推进委托节点,而不必进入阻塞接口。
 * 有实际进展返回 true;当前无事可做返回 false。同一张图的委托回调始终串行执行。 */
bool lamflow_graph_pump_step(LamFlowGraph*);
/* 有预算地推进宿主回调,最多执行 max_steps 步;返回实际推进步数。
 * 预算限制回调数,不限制墙钟时间,也不能抢占线程池上已经运行的算子。 */
size_t lamflow_graph_pump_steps(LamFlowGraph*, size_t max_steps);
/* 事件循环集成：引擎有新活动需要宿主关注时调用 cb(user)。
 * 回调可能来自任意引擎线程，只能做线程安全的“投递到事件循环”动作，不得直接调用
 * lamflow_graph_*。通知为合并的边沿触发：收到后应在事件循环线程反复调用 pump_step，
 * 直到返回 false，才会重新武装下一次通知。cb=NULL 表示移除。
 *
 * ⚠ **每张图只有一个回调槽,再次安装是替换而非追加。** 通知也是**全图**的 ——
 * 只说“某处有进展”,不说是哪个端口有输出、哪个队列腾出空位。
 * 推论:一个宿主里若有多处想被唤醒(等图跑完、等某端口出包、等输入口有空位),
 * 必须自己建一层分发 —— 由一个持有者安装本回调,再广播给各个等待者,各自重查自己的
 * 条件。**第二次调用本函数会静默冲掉前一个回调**,症状是图停止推进,既无错误码也无日志。
 *
 * 但先想清楚是否真需要第二个唤醒消费者:**要拿输出就用 lamflow_graph_observe**(见上) ——
 * 它本就支持同端口多订阅者,与本回调槽是两套机制,不冲突。代价是它那几条约束
 * (注册须在 start 前、注册后不可注销、回调在派发线程上内联跑且 pkt 是借用的),
 * 见其自身说明。本回调槽留给「等图跑完 / 等输入口有空位」这类没有专门订阅接口的需求。 */
LamFlowStatus lamflow_graph_set_wakeup_callback(
    LamFlowGraph*, void (*cb)(void* user), void* user);

/* 暂停 / 恢复调度(调试、限速用)。暂停期间已在执行的算子不受影响;
 * 送包仍会入队,只是不被调度。cancel 优先于 pause。start/reset/shutdown 等生命周期
 * 转换期间调用暂停或恢复是 no-op,旧轮控制不会泄漏到下一轮。 */
void lamflow_graph_pause(LamFlowGraph*);
void lamflow_graph_resume(LamFlowGraph*);

/* 图级错误描述。注意 lamflow_last_error() 是**线程局部**的:算子在引擎工作线程上
 * 失败时,其错误文本不会出现在宿主线程的 lamflow_last_error() 里。要拿到那条信息,
 * 用本函数。返回值复制到调用线程的缓冲,生命周期至本线程下次调用本函数,不得 free。 */
const char* lamflow_graph_last_error(LamFlowGraph*);

/* ---------- 全局水位:内部边与 Poller 队列的统计 ----------
 * 默认内部边不限容量。需要逐节点无损限制时,在 YAML 节点上设置:
 *     input_queues:
 *       packets: 8
 *       ports:
 *         video: { packets: 2 }
 *         metadata: { packets: 32 }
 *         control: { packets: 0 }
 * 默认值作用于每个正向输入口;端口覆盖替换默认值,显式 0 = 不限。
 * 满时生产者保留已完成输出并让出 worker,下游出队后恢复,因此不会用「阻塞 worker」
 * 的方式把 diamond 图锁死。也可在同一字段中按端口分别配置 overflow: block(默认无损,
 * 仅内部边支持有界)/ drop_oldest / drop_newest / latest(容量恒为 1)。
 *
 * 因此给整张图一个总预算(YAML 顶层):
 *     max_queued_packets: 500          # 全图在途包数上限(0 = 不限)
 * 超限时**把压力转化成图输入口的背压**:lamflow_input_send 阻塞、try_send 返回
 * LAMFLOW_ERR_WOULD_BLOCK。只在图输入口刹车是安全的 —— 它在图内没有上游,
 * 不可能参与循环等待,所以这个兜底不会把 diamond 死锁带回来。
 *
 * Poller 队列也计入包数与字节统计。字节数是 payload 浅尺寸诊断值,不参与容量限制;
 * 已注册 type descriptor 的自定义 payload 按固定对象 size 计量,未注册布局仍计 0。 */
size_t lamflow_graph_total_queued(LamFlowGraph*);         /* 全图在途包数 */
uint64_t lamflow_graph_total_queued_bytes(LamFlowGraph*); /* 仅可计量部分之和 */

/* ---------- 内省 / 排障 ---------- */
/* 当前图状态(状态机见设计文档 §6.3)。调试与 UI 用。 */
typedef enum {
  LAMFLOW_STATE_CREATED = 0,
  LAMFLOW_STATE_INITIALIZED = 1,
  LAMFLOW_STATE_RUNNING = 2,
  LAMFLOW_STATE_DRAINING = 3,  /* 输入已关,仍在排空 */
  LAMFLOW_STATE_TERMINATED = 4,
} LamFlowGraphState;
LamFlowGraphState lamflow_graph_state(LamFlowGraph*);

/* 拓扑枚举(供可视化 / 调试器 / 通用工具使用;名字生命周期随 graph)。 */
size_t lamflow_graph_num_input_ports(LamFlowGraph*);
const char* lamflow_graph_input_port_name(LamFlowGraph*, size_t idx);
size_t lamflow_graph_num_output_ports(LamFlowGraph*);
const char* lamflow_graph_output_port_name(LamFlowGraph*, size_t idx);
size_t lamflow_graph_num_nodes(LamFlowGraph*);
const char* lamflow_graph_node_name(LamFlowGraph*, size_t idx);
size_t lamflow_graph_node_num_input_ports(LamFlowGraph*, size_t node_idx);
const char* lamflow_graph_node_input_port_name(
    LamFlowGraph*, size_t node_idx, size_t port_idx);

/* ---------- 节点级统计:让「卡死」可定位 ----------
 * 若某算子内部阻塞(网络调用、死循环、等锁),它会占住一个 executor 线程;
 * 若干个就把线程池掏空,整图静止。此时 wait_done_timeout 只能告诉你「超时了」,
 * **不能告诉你是哪个节点** —— 生产环境里就是一个毫无线索的挂起。
 *
 * 引擎在进入算子回调时记时间戳、退出时清除(开销可忽略),于是:
 *   LamFlowNodeStats st = { .struct_size = sizeof(st) };
 *   lamflow_graph_node_stats(g, i, &st);
 *   → st.running == true && st.running_for_us == 42'300'000  即「detect 卡了 42 秒」
 *
 * 另可在 YAML 顶层配 watchdog:
 *     watchdog_ms: 5000    # 单次回调超过此时长即打一条 WARN 日志(0 = 关闭)
 *
 * ⚠ 引擎**无法中断**卡住的算子(与 cancel 同理,没有抢占)。这一层能做的只有
 *   「让你看见」;真正的修复是算子自身要有超时逻辑。
 *
 * 若要逐次调用的**时间线**(而非上面这些聚合值),在 YAML 顶层配:
 *     trace_capacity: 4096  # 有界事件环容量(条数, 0 = 关闭)
 * 开启后每次 Initialize/BeginRun/Process/EndRun/Shutdown 记一条 span,经 lamflow_graph_to_chrome_trace() 导出成
 * chrome://tracing / perfetto 可读的 JSON。开启会强制统计为 full,故不宜在稳态生产长开。
 *
 * struct_size 约定:调用方**必须**填 sizeof(LamFlowNodeStats)。引擎写出完整结构体,
 * 故 struct_size 小于引擎的 sizeof 时会**明确失败**(返回 false + 置错误),而不是越界写坏
 * 调用方的缓冲 —— 换句话说它是**溢出护栏**:统计项增加后,老宿主重编即可(拿到的是
 * 干净的报错,不是内存损坏)。这里用 struct_size 而非固定预留字段(与 LamFlowBuffer 的
 * 做法不同)—— 因为统计项天然会持续增加,而 LamFlowBuffer 在热路径上、形状稳定。 */
typedef struct {
  uint32_t struct_size; /* 入参:sizeof(LamFlowNodeStats) */
  uint32_t reserved0;
  const char* node_name;   /* 生命周期随 graph */
  const char* kernel_name;
  bool running;            /* 当前是否正在执行算子回调 */
  int64_t running_for_us;  /* running 时:本次已执行多久;否则 0 */
  uint64_t processed;      /* 累计 process 调用次数 */
  uint64_t errors;         /* 累计失败次数 */
  /* 仅累计 kernel 的 process 回调执行时间(从进入回调到返回)。
   * 不包含输出 staging 刷新、下游入队、poller/observer 回调或宿主取包等待。
   * 需要观察端到端延迟请使用带 e2e 的诊断视图/字段，而不要用此值。 */
  int64_t total_process_us;
  int64_t max_process_us;   /* 单次 process 回调的最长执行时间,同样不含派发开销 */
  uint64_t packets_in;      /* 累计从输入口取走的包数 */
  uint64_t packets_out;     /* 累计产出并派发下游的包数 */
  size_t peak_queue_depth;  /* 下游入队时观察到的队列深度峰值(高水位)*/
  size_t queued;            /* 该节点所有输入边的积压总数 */
} LamFlowNodeStats;

bool lamflow_graph_node_stats(LamFlowGraph*, size_t node_idx, LamFlowNodeStats* out);

/* 节点单个输入口的无损背压统计。packet_capacity 为 0 表示不限。
 * queued_* 是已经入队的量;reserved_packets 是上游已预留、仍保留在 staging 的量。
 * queued_bytes / peak_queued_bytes 仅作 payload 浅尺寸诊断,不参与容量限制。
 * blocked_for_us 是当前连续阻塞时长;total_blocked_us 包含当前这段。 */
typedef struct {
  uint32_t struct_size; /* 入参:sizeof(LamFlowInputQueueStats) */
  uint32_t reserved0;
  const char* node_name;
  const char* port_name;
  const char* producer_name; /* 图输入直接生产时为空串 */
  size_t packet_capacity;
  size_t queued_packets;
  uint64_t queued_bytes;
  size_t reserved_packets;
  size_t peak_queued_packets;
  uint64_t peak_queued_bytes;
  bool blocked;
  uint8_t reserved1[7];
  uint64_t blocked_for_us;
  uint64_t block_events;
  uint64_t total_blocked_us;
} LamFlowInputQueueStats;

bool lamflow_graph_input_queue_stats(
    LamFlowGraph*, size_t node_idx, size_t port_idx, LamFlowInputQueueStats* out);

/* 算子自报计数器的读取(见 lamflow_ctx_counter_add);不存在返回 0 */
int64_t lamflow_graph_counter_value(LamFlowGraph*, const char* name);
size_t lamflow_graph_counter_count(LamFlowGraph*);
const char* lamflow_graph_counter_name(LamFlowGraph*, size_t idx);
/* 拓扑与状态的可读快照(节点、边、队列深度)。
 * 返回值存放于**线程局部**缓冲,生命周期至本线程下次调用本函数 ——
 * 故多线程同时调用不会互相踩踏。 */
const char* lamflow_graph_dump(LamFlowGraph*);
typedef enum {
  LAMFLOW_DOT_TOPOLOGY = 0,
  LAMFLOW_DOT_COMPACT = 1,
  LAMFLOW_DOT_DIAGNOSTICS = 2,
} LamFlowDotView;
/* Graphviz DOT 导出(`dot -Tsvg` 可渲染),显式选择 topology / compact / diagnostics。
 * 返回值同 dump:存放于线程局部缓冲,生命周期至本线程下次调用本函数,调用方不得 free。
 * 非法 view 返回空串并设置 last_error。 */
const char* lamflow_graph_to_dot_view(LamFlowGraph*, LamFlowDotView view);
/* 逐次调用 trace 的导出:Chrome Trace Event Format 的 JSON(chrome://tracing / perfetto
 * 可直接打开),从而看到「哪个节点在什么时刻、在哪个线程上跑了多久」的时间线。
 *
 * 需在 YAML 顶层配 `trace_capacity: N`(条数, 0 = 关闭)开启:开启时每次 Initialize/BeginRun/Process/EndRun/Shutdown
 * 回调记一条 span 进有界环(满了丢最旧),并**强制**统计提升为 full(需每次回调计时);
 * 未开启时返回一个合法的空 trace(`{"traceEvents":[],...}`)。
 * 返回值同 dump:存放于线程局部缓冲,生命周期至本线程下次调用本函数,调用方不得 free。 */
const char* lamflow_graph_to_chrome_trace(LamFlowGraph*);
/* 指定边的当前积压包数;端口不存在返回 LAMFLOW_INVALID_ID。 */
size_t lamflow_graph_queue_depth(LamFlowGraph*, const char* port);

/* 该边累计**被丢弃**的包数(含各下游端口的 drop_oldest/drop_newest/latest 及反馈边替换)。
 * 丢包绝不静默:除本计数外,按 (消费者, 端口, 原因) 在首次及 2 的幂次时打 WARN 日志。 */
uint64_t lamflow_graph_dropped_count(LamFlowGraph*, const char* port);

/* ---------- 输入策略与输入队列(节点级可配,在 YAML 里声明)----------
 * 输入触发语义(input_policy)与队列容量/溢出语义(input_queues)完全正交:
 *
 *   nodes:
 *     - name: "detect"
 *       kernel: "Detector"
 *       input_ports: ["frames"]
 *       input_queues: { packets: 2, overflow: "drop_oldest" }
 *
 * input_policy.type 取值(决定多个输入口如何凑成一次 Process):
 *   "sync"       默认。所有输入口齐备才触发,按时间戳对齐。
 *   "immediate"  各输入口独立触发,不等其它口。适合无需对齐的旁路处理。
 *   "sync_set"   分组对齐:用 sets 把输入口分成若干组,**组内**按时间戳对齐,
 *                组间互不等待。仅当确实需要「组间互不等待」时使用;
 *                单个 set 覆盖全部输入口与默认 sync 等价,应直接省略。
 *                某组触发时只填充该组的输入口,其它组为空且包留在队列中等待后续调用。
 *   "batch"      攒够 capacity 个**按时间戳对齐元组**再一次性交给算子,支持多个输入口。
 *                算子里用 lamflow_ctx_input_count / _input_at 遍历这一批。
 *
 * input_queues.overflow 取值(决定各普通正向输入口队列满时的行为):
 *   "block"       默认。无损协作式背压(仅内部边支持 packets > 0;packets: 0 为无界)。
 *   "drop_oldest" 有界(packets >= 1),满时驱逐队头最旧包并保留最新包。
 *   "drop_newest" 有界(packets >= 1),满时丢弃新到包并保留已有旧包。
 *   "latest"      仅保留最新 1 个包(必须显式 packets: 1)。 */

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LAMFLOW_H_ */
