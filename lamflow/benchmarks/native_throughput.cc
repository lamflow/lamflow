#include "lamflow/flow.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

LamFlowStatus BufferAllocProcess(void*, LamFlowContext* context) {
  constexpr int64_t kShape[] = {3072, 4096, 3};
  constexpr std::size_t kBytes = 3072 * 4096 * 3 * 2;
  LamFlowBuffer view{};
  LamFlowPacket packet =
      lamflow_packet_new_buffer_uninit(3, kShape, LAMFLOW_DTYPE_F16, 0, &view);
  if (packet.payload == nullptr) {
    lamflow_ctx_set_error(context, lamflow_last_error());
    return LAMFLOW_ERR_KERNEL;
  }
  std::memset(view.data, 0x5a, kBytes);
  lamflow_packet_drop(&packet);
  return LAMFLOW_OK;
}

void BufferAllocContract(void*, LamFlowContract* contract) {
  for (std::size_t index = 0; index < lamflow_contract_num_inputs(contract); ++index) {
    lamflow_contract_input_set_any(contract, index);
  }
  for (std::size_t index = 0; index < lamflow_contract_num_outputs(contract); ++index) {
    lamflow_contract_output_set_any(contract, index);
  }
}

void RegisterBufferAllocKernel() {
  static const LamFlowKernelVTable vtable{
      .create = nullptr,
      .get_contract = BufferAllocContract,
      .initialize = nullptr,
      .begin_run = nullptr,
      .process = BufferAllocProcess,
      .end_run = nullptr,
      .shutdown = nullptr,
      .destroy = nullptr,
  };
  static const bool registered =
      lamflow_register_kernel_with_language("BufferAllocKernel", &vtable, nullptr,
                                           LAMFLOW_KERNEL_LANGUAGE_C) == LAMFLOW_OK;
  if (!registered) {
    throw std::runtime_error(std::string("register BufferAllocKernel: ") +
                             lamflow_last_error());
  }
}

void Check(LamFlowStatus status, const char* operation) {
  if (status != LAMFLOW_OK) {
    throw std::runtime_error(std::string(operation) + ": " + lamflow_last_error());
  }
}

struct GraphRun {
  LamFlowGraph* graph = nullptr;
  LamFlowInput* input = nullptr;
  LamFlowPoller* poller = nullptr;

  explicit GraphRun(const char* kernel) {
    const std::string yaml =
        "max_queue_size: 1000000\n"
        "executors:\n"
        "  - { name: \"host\", type: \"DelegatingExecutor\" }\n"
        "nodes:\n"
        "  - { name: \"node\", kernel: \"" +
        std::string(kernel) +
        "\", executor: \"host\", input_ports: [\"in\"], output_ports: [\"out\"] }\n"
        "input_ports: [\"in\"]\n"
        "output_ports: [\"out\"]\n";

    graph = lamflow_graph_new();
    if (graph == nullptr) throw std::runtime_error(lamflow_last_error());
    Check(lamflow_graph_init_from_yaml(graph, yaml.c_str()), "init_from_yaml");
    poller = lamflow_graph_add_poller(graph, "out");
    if (poller == nullptr) throw std::runtime_error(lamflow_last_error());
    input = lamflow_graph_input(graph, "in");
    if (input == nullptr) throw std::runtime_error(lamflow_last_error());
    Check(lamflow_graph_start(graph), "start");
  }

  GraphRun(const GraphRun&) = delete;
  GraphRun& operator=(const GraphRun&) = delete;

  ~GraphRun() {
    lamflow_input_free(input);
    lamflow_poller_free(poller);
    lamflow_graph_free(graph);
  }

  void RoundTrip(LamFlowPacket packet) {
    Check(lamflow_input_send(input, packet), "send");
    LamFlowPacket output{};
    if (lamflow_poller_next_status(poller, &output) != LAMFLOW_OK) {
      throw std::runtime_error(std::string("poller.next: ") + lamflow_last_error());
    }
    lamflow_packet_drop(&output);
  }
};

struct OwnedPacket {
  LamFlowPacket packet{};

  explicit OwnedPacket(LamFlowPacket value) : packet(value) {}
  OwnedPacket(const OwnedPacket&) = delete;
  OwnedPacket& operator=(const OwnedPacket&) = delete;
  ~OwnedPacket() { lamflow_packet_drop(&packet); }
};

struct Result {
  std::string name;
  std::size_t iterations;
  std::size_t payload_bytes;
  double packets_per_second;
  double nanoseconds_per_packet;
};

Result RunKernelAllocationBenchmark(std::size_t iterations, std::size_t pool_bytes) {
  RegisterBufferAllocKernel();
  const std::string yaml =
      "buffer_pool_max_bytes: " + std::to_string(pool_bytes) +
      "\n"
      "nodes:\n"
      "  - { name: \"allocator\", kernel: \"BufferAllocKernel\", input_ports: [\"in\"] }\n"
      "input_ports: [\"in\"]\n";
  LamFlowGraph* graph = lamflow_graph_new();
  if (graph == nullptr) {
    throw std::runtime_error(lamflow_last_error());
  }
  if (lamflow_graph_init_from_yaml(graph, yaml.c_str()) != LAMFLOW_OK ||
      lamflow_graph_start(graph) != LAMFLOW_OK) {
    const std::string error = lamflow_last_error();
    lamflow_graph_free(graph);
    throw std::runtime_error("buffer allocation graph: " + error);
  }
  LamFlowInput* input = lamflow_graph_input(graph, "in");
  if (input == nullptr) {
    const std::string error = lamflow_last_error();
    lamflow_graph_free(graph);
    throw std::runtime_error("buffer allocation input: " + error);
  }
  const std::size_t warmup = iterations / 10 + 1;
  for (std::size_t index = 0; index < warmup; ++index) {
    Check(lamflow_input_send(input, lamflow_packet_from_i64(0, static_cast<int64_t>(index))),
          "buffer allocation warmup");
    Check(lamflow_graph_wait_until_idle(graph), "buffer allocation warmup idle");
  }
  const auto begin = Clock::now();
  for (std::size_t index = 0; index < iterations; ++index) {
    Check(lamflow_input_send(
              input, lamflow_packet_from_i64(0, static_cast<int64_t>(warmup + index))),
          "buffer allocation send");
    Check(lamflow_graph_wait_until_idle(graph), "buffer allocation idle");
  }
  const auto elapsed = Clock::now() - begin;
  lamflow_graph_close_all_inputs(graph);
  Check(lamflow_graph_wait_done(graph), "buffer allocation done");
  lamflow_input_free(input);
  lamflow_graph_free(graph);
  const double seconds = std::chrono::duration<double>(elapsed).count();
  constexpr std::size_t kBytes = 3072 * 4096 * 3 * 2;
  const std::string name =
      pool_bytes == 0
          ? "c_api/callback_allocation_pool_off"
          : "c_api/callback_allocation_pool_" + std::to_string(pool_bytes / (1024 * 1024)) + "m";
  return {name,
          iterations, kBytes, static_cast<double>(iterations) / seconds,
          seconds * 1e9 / static_cast<double>(iterations)};
}

template <typename MakePacket>
Result RunBenchmark(const char* name, std::size_t iterations, std::size_t payload_bytes,
                    MakePacket make_packet, const char* kernel) {
  GraphRun run(kernel);
  const std::size_t warmup = iterations / 10 + 1;
  int64_t timestamp = 0;

  for (std::size_t index = 0; index < warmup; ++index) {
    run.RoundTrip(make_packet(timestamp++));
  }

  const auto begin = Clock::now();
  for (std::size_t index = 0; index < iterations; ++index) {
    run.RoundTrip(make_packet(timestamp++));
  }
  const auto elapsed = Clock::now() - begin;
  const double seconds = std::chrono::duration<double>(elapsed).count();
  const double packets_per_second = static_cast<double>(iterations) / seconds;
  const double nanoseconds_per_packet = seconds * 1e9 / static_cast<double>(iterations);

  return {name, iterations, payload_bytes, packets_per_second, nanoseconds_per_packet};
}

Result RunAllocationBenchmark(std::size_t iterations) {
  constexpr int64_t kShape[] = {3072, 4096, 3};
  constexpr std::size_t kBytes = 3072 * 4096 * 3 * 2;
  const auto begin = Clock::now();
  for (std::size_t index = 0; index < iterations; ++index) {
    LamFlowBuffer view{};
    OwnedPacket packet(
        lamflow_packet_new_buffer(3, kShape, LAMFLOW_DTYPE_F16, static_cast<int64_t>(index), &view));
    if (packet.packet.payload == nullptr) {
      throw std::runtime_error(std::string("new_buffer: ") + lamflow_last_error());
    }
  }
  const auto elapsed = Clock::now() - begin;
  const double seconds = std::chrono::duration<double>(elapsed).count();
  const double packets_per_second = static_cast<double>(iterations) / seconds;
  return {"c_api/allocation/3072x4096x3_f16", iterations, kBytes, packets_per_second,
          seconds * 1e9 / static_cast<double>(iterations)};
}

}  // namespace

int main(int argc, char** argv) {
  try {
    std::size_t iterations = 10000;
    bool json = false;
    for (int index = 1; index < argc; ++index) {
      const std::string argument = argv[index];
      if (argument == "--json") {
        json = true;
      } else {
        iterations = static_cast<std::size_t>(std::stoull(argument));
      }
    }
    std::vector<Result> results;
    results.push_back(RunKernelAllocationBenchmark(std::max<std::size_t>(1, iterations / 100), 0));
    results.push_back(
        RunKernelAllocationBenchmark(std::max<std::size_t>(1, iterations / 100), 64 * 1024 * 1024));
    results.push_back(
        RunKernelAllocationBenchmark(std::max<std::size_t>(1, iterations / 100), 256 * 1024 * 1024));
    results.push_back(RunAllocationBenchmark(std::max<std::size_t>(1, iterations / 100)));
    results.push_back(RunBenchmark(
        "c_api/pass_through/i64", iterations, sizeof(int64_t),
        [](int64_t timestamp) { return lamflow_packet_from_i64(0, timestamp); },
        "PassThroughKernel"));

    constexpr int64_t kLargeShape[] = {512, 512, 3};
    LamFlowBuffer large_view{};
    OwnedPacket large(lamflow_packet_new_buffer(3, kLargeShape, LAMFLOW_DTYPE_U8, 0, &large_view));
    results.push_back(RunBenchmark(
        "c_api/pass_through/buffer_768k", iterations, 512 * 512 * 3,
        [&large](int64_t timestamp) {
          LamFlowPacket packet = lamflow_packet_clone(&large.packet);
          packet.timestamp = timestamp;
          return packet;
        },
        "PassThroughKernel"));

    constexpr int64_t kSmallShape[] = {16, 16};
    LamFlowBuffer small_view{};
    OwnedPacket small(lamflow_packet_new_buffer(2, kSmallShape, LAMFLOW_DTYPE_U8, 0, &small_view));
    results.push_back(RunBenchmark(
        "c_api/invert/buffer_256b", iterations, 16 * 16,
        [&small](int64_t timestamp) {
          LamFlowPacket packet = lamflow_packet_clone(&small.packet);
          packet.timestamp = timestamp;
          return packet;
        },
        "InvertKernel"));

    const std::size_t large_iterations = iterations > 100 ? iterations / 100 : 1;
    results.push_back(RunBenchmark(
        "c_api/invert/buffer_768k", large_iterations, 512 * 512 * 3,
        [&large](int64_t timestamp) {
          LamFlowPacket packet = lamflow_packet_clone(&large.packet);
          packet.timestamp = timestamp;
          return packet;
        },
        "InvertKernel"));
    if (json) {
      std::cout << "{\"language\":\"cpp\",\"results\":[";
      for (std::size_t index = 0; index < results.size(); ++index) {
        if (index != 0) std::cout << ',';
        const auto& result = results[index];
        std::cout << "{\"name\":\"" << result.name << "\",\"iterations\":"
                  << result.iterations << ",\"payload_bytes\":" << result.payload_bytes
                  << ",\"packets_per_second\":" << result.packets_per_second
                  << ",\"nanoseconds_per_packet\":" << result.nanoseconds_per_packet;
        if (result.payload_bytes != 0) {
          std::cout << ",\"mib_per_second\":"
                    << result.packets_per_second * static_cast<double>(result.payload_bytes) /
                           (1024.0 * 1024.0);
        }
        std::cout << '}';
      }
      std::cout << "]}\n";
    } else {
      for (const auto& result : results) {
        std::cout << std::left << std::setw(34) << result.name << std::right << std::fixed
                  << std::setprecision(1) << std::setw(14) << result.packets_per_second
                  << " pkt/s" << std::setw(14) << result.nanoseconds_per_packet << " ns/pkt";
        if (result.payload_bytes != 0) {
          std::cout << std::setw(12)
                    << result.packets_per_second * static_cast<double>(result.payload_bytes) /
                           (1024.0 * 1024.0)
                    << " MiB/s";
        }
        std::cout << '\n';
      }
    }
  } catch (const std::exception& error) {
    std::cerr << "benchmark failed: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
