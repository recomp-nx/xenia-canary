/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/backend/x64/x64_memtrace.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "xenia/base/byte_order.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/memory.h"
#include "xenia/cpu/ppc/ppc_context.h"

DEFINE_bool(memtrace, false,
            "Emit a call in front of every guest memory access so that the "
            "accesses can be recorded (create memtrace.go in memtrace_path to "
            "record). Slows the guest down while on.",
            "CPU");
DEFINE_path(memtrace_path, "",
            "Folder of memtrace.go and the memtrace_<N>.bin recordings (the "
            "working folder when empty).",
            "CPU");
DEFINE_uint64(memtrace_accesses, 37748736,
              "Accesses in one recording (16 bytes each).", "CPU");

namespace xe {
namespace cpu {
namespace backend {
namespace x64 {

namespace {

struct Record {
  uint32_t ea, value, pc;
  uint16_t thread;
  uint8_t size, flags;
};
static_assert(sizeof(Record) == 16, "a record is 16 bytes");

constexpr uint32_t kBlock = 4096;

std::atomic<uint8_t> g_recording{0};  // tested by the emitted code (a byte)
static_assert(sizeof(std::atomic<uint8_t>) == 1, "the emitted code tests one byte");
std::atomic<uint32_t> g_generation{0};  // the recording's number, 0: none yet
std::atomic<uint64_t> g_records{0};    // records handed in this recording
std::mutex g_mutex;
std::vector<Record> g_trace;
std::once_flag g_watcher_once;

struct Block {
  Record at[kBlock];
  uint32_t n = 0;
  uint32_t of = 0;
};
thread_local std::unique_ptr<Block> t_block;

std::filesystem::path Folder() {
  std::filesystem::path p = cvars::memtrace_path;
  if (p.empty()) {
    std::error_code ec;
    p = std::filesystem::current_path(ec);
  }
  return p;
}

void Flush(Block& b) {
  if (!b.n) return;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (b.of == g_generation.load(std::memory_order_relaxed) &&
      g_recording.load(std::memory_order_relaxed)) {
    g_trace.insert(g_trace.end(), b.at, b.at + b.n);
    g_records.fetch_add(b.n, std::memory_order_relaxed);
  }
  b.n = 0;
}

void Write(uint32_t generation) {
  std::vector<Record> trace;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    trace.swap(g_trace);
  }
  const auto folder = Folder();
  const auto bin = folder / ("memtrace_" + std::to_string(generation) + ".bin");
  const auto txt = folder / ("memtrace_" + std::to_string(generation) + ".txt");
  if (std::FILE* f = std::fopen(bin.string().c_str(), "wb")) {
    std::fwrite(trace.data(), sizeof(Record), trace.size(), f);
    std::fclose(f);
  }
  if (std::FILE* f = std::fopen(txt.string().c_str(), "w")) {
    std::fprintf(f,
                 "records %zu\nrecord_bytes 16\nfields ea value pc thread size "
                 "flags\nflags store=1 vector=2 reserved=4 prefetch=8\n",
                 trace.size());
    std::fclose(f);
  }
  XELOGI("memtrace: recording {} written: {} accesses to {}", generation,
         trace.size(), bin.string());
}

// Looks for memtrace.go, starts a recording, and writes it out once full.
void Watcher() {
  for (;;) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto go = Folder() / "memtrace.go";
    if (!g_recording.load(std::memory_order_relaxed)) {
      std::error_code ec;
      if (!std::filesystem::exists(go, ec)) continue;
      std::filesystem::remove(go, ec);
      {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_trace.clear();
        g_trace.reserve(size_t(cvars::memtrace_accesses) + kBlock * 64);
        g_records.store(0, std::memory_order_relaxed);
        g_generation.fetch_add(1, std::memory_order_relaxed);
      }
      XELOGI("memtrace: recording {} started ({} accesses)",
             g_generation.load(), cvars::memtrace_accesses);
      g_recording.store(1, std::memory_order_release);
      continue;
    }
    if (g_records.load(std::memory_order_relaxed) < cvars::memtrace_accesses) {
      continue;
    }
    g_recording.store(0, std::memory_order_release);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Write(g_generation.load(std::memory_order_relaxed));
  }
}

}  // namespace

bool MemTraceEnabled() {
  static const bool on = [] {
    if (!cvars::memtrace) return false;
    std::call_once(g_watcher_once, [] { std::thread(Watcher).detach(); });
    XELOGI("memtrace: on; create memtrace.go in {} to record",
           Folder().string());
    return true;
  }();
  return on;
}

const uint8_t* MemTraceRecordingFlag() {
  return reinterpret_cast<const uint8_t*>(&g_recording);
}

void MemTraceAccess(void* raw_context, uint64_t host_address, uint64_t info) {
  if (!g_recording.load(std::memory_order_relaxed)) return;
  auto ctx = reinterpret_cast<ppc::PPCContext*>(raw_context);
  uint32_t ea = uint32_t(
      reinterpret_cast<const uint8_t*>(host_address) - ctx->virtual_membase);
  // The 4 KB the physical view from 0xE0000000 lies higher where pages are
  // 64 KB (ComputeMemoryAddress's fixup).
  if (ea >= 0xE0001000u && xe::memory::allocation_granularity() > 0x1000) {
    ea -= 0x1000;
  }
  if (ea >= 0x7FC00000u && ea <= 0x7FFFFFFFu) return;  // MMIO
  const uint32_t size = uint32_t(info >> 32) & 0xFFFF;
  const uint8_t flags = uint8_t(info >> 48);
  uint32_t value = 0;
  if (size == 4 && !(flags & (kMemTraceStore | kMemTracePrefetch))) {
    uint32_t w;
    std::memcpy(&w, reinterpret_cast<const void*>(host_address), 4);
    value = xe::byte_swap(w);
  }
  if (!t_block) t_block = std::make_unique<Block>();
  Block& b = *t_block;
  const uint32_t now = g_generation.load(std::memory_order_relaxed);
  if (b.of != now) {
    b.of = now;
    b.n = 0;
  }
  b.at[b.n++] = {ea, value, uint32_t(info), uint16_t(ctx->thread_id),
                 uint8_t(size > 255 ? 255 : size), flags};
  if (b.n == kBlock) Flush(b);
}

}  // namespace x64
}  // namespace backend
}  // namespace cpu
}  // namespace xe
