/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

// memtrace: a recording of the guest's memory accesses, for a cache model and a
// prefetch rule search run elsewhere (the trace's reader is not part of
// Xenia).
//
// With --memtrace=true the x64 JIT puts a call in front of every guest memory
// access (loads, stores, lvlx / lvrx / stvlx / stvrx, lwarx / stwcx., the
// compare-and-swaps, dcbz and dcbt). The call does nothing until a recording
// runs: create the file memtrace.go in --memtrace_path (the working folder
// when empty) while the game plays. The next --memtrace_accesses accesses are
// written to memtrace_<N>.bin there, and memtrace.go is removed. Create it
// again for the next recording (N counts up for the run).
//
// The file: 16-byte records, little-endian, in the order the threads' blocks
// of 4,096 filled (inside a block a thread's own order):
//   uint32 ea      the guest address
//   uint32 value   the word a 4-byte load got (as the guest sees it), else 0
//   uint32 pc      the guest instruction
//   uint16 thread  the guest thread's id (its low 16 bits)
//   uint8  size    bytes (16 for the vector forms, 32 / 128 for dcbz, the
//                  cache line for dcbt)
//   uint8  flags   kMemTraceStore | kMemTraceVector | kMemTraceReserved |
//                  kMemTracePrefetch
// memtrace_<N>.txt beside it says how many records it holds.
// Accesses to the MMIO range (0x7FC00000 - 0x7FFFFFFF) are left out.

#ifndef XENIA_CPU_BACKEND_X64_X64_MEMTRACE_H_
#define XENIA_CPU_BACKEND_X64_X64_MEMTRACE_H_

#include <cstdint>

namespace xe {
namespace cpu {
namespace backend {
namespace x64 {

enum MemTraceFlags : uint8_t {
  kMemTraceStore = 1 << 0,
  kMemTraceVector = 1 << 1,
  kMemTraceReserved = 1 << 2,
  kMemTracePrefetch = 1 << 3,
};

// Whether the JIT emits the calls (--memtrace, read once).
bool MemTraceEnabled();
// The byte the emitted code tests before it calls (nonzero: recording).
const uint8_t* MemTraceRecordingFlag();
// The call: host_address of the access, info = pc | size << 32 | flags << 48.
void MemTraceAccess(void* raw_context, uint64_t host_address, uint64_t info);

}  // namespace x64
}  // namespace backend
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_BACKEND_X64_X64_MEMTRACE_H_
