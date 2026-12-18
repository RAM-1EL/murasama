/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <vector>

#include <rex/chrono/clock.h>
#include <rex/stream.h>
#include <rex/system/kernel_state.h>
#include <rex/system/util/string_utils.h>  // For TranslateAnsiStringAddress
#include <rex/system/xobject.h>
// #include <rex/kernel/xboxkrnl/private.h>  // TODO: JIT only
#include <rex/system/xenumerator.h>
#include <rex/system/xevent.h>
#include <rex/system/xfile.h>
#include <rex/system/xmodule.h>
#include <rex/system/xmutant.h>
#include <rex/system/xnotifylistener.h>
#include <rex/system/xsemaphore.h>
#include <rex/system/xsymboliclink.h>
#include <rex/system/xthread.h>
#include <rex/sys_counters.h>

#include "global_lock_spin.h"
#include <rex/ui/switch_boot_mark.h>

#if REX_PLATFORM_SWITCH2
#include <atomic>
#include <chrono>
#include <cstdio>
// Switch 2 port: what each guest thread waits on, for the stall report in boot.txt (switch_perf.cpp). kaiHEN gives no
// debugger: a black screen with every thread idle needs to say which objects the game's threads block on.
namespace {
struct WaitSlot {
  std::atomic<uint64_t> since_ns{0};  // 0 = not waiting
  uint32_t thread_id = 0;
  uint32_t lr = 0;
  uint32_t count = 0;
  uint32_t type[2] = {};
  uint32_t handle[2] = {};
  int64_t timeout_ms = -1;
  char thread[24] = {};
  char object[2][20] = {};
  std::atomic<uint32_t> sleeps{0};  // KeDelayExecutionThread calls (XThread::Delay)
  uint32_t sleeps_reported = 0;
  uint32_t sleeps_logged = 0;  // Switch 2 (2026-12-15): RexSwitchSleepReport's own mark
  uint32_t sleep_lr = 0;
  uint32_t sleep_ms = 0;
  uint32_t guest_thread = 0;  // the thread's KTHREAD (critical section owners name it)
  // The critical section it waits for (RtlEnterCriticalSection), 0 if none.
  uint32_t cs = 0, cs_owner = 0, cs_lr = 0;
  int32_t cs_lock = 0, cs_recursion = 0;
};
constexpr uint32_t kWaitSlots = 64;
WaitSlot g_wait_slots[kWaitSlots];
std::atomic<uint32_t> g_wait_slot_count{0};
thread_local int t_wait_slot = -2;

uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

WaitSlot* CurrentSlot(uint32_t* lr) {
  if (t_wait_slot == -2) {
    const uint32_t i = g_wait_slot_count.fetch_add(1, std::memory_order_relaxed);
    t_wait_slot = i < kWaitSlots ? int(i) : -1;
  }
  if (t_wait_slot < 0) return nullptr;
  WaitSlot* slot = &g_wait_slots[t_wait_slot];
  auto* thread = rex::system::XThread::GetCurrentThread();
  slot->thread_id = thread ? thread->thread_id() : 0;
  slot->guest_thread = thread ? thread->guest_object() : 0;
  std::snprintf(slot->thread, sizeof(slot->thread), "%s", thread ? thread->name().c_str() : "host");
  *lr = 0;
  if (auto* ts = rex::runtime::ThreadState::Get()) {
    if (ts->context()) *lr = uint32_t(ts->context()->lr);
  }
  return slot;
}

struct WaitMark {
  WaitSlot* slot = nullptr;
  WaitMark(rex::system::XObject* const* objects, uint32_t count, const uint64_t* timeout) {
    uint32_t lr = 0;
    slot = CurrentSlot(&lr);
    if (!slot) return;
    slot->lr = lr;
    slot->count = count;
    for (uint32_t k = 0; k < 2; ++k) {
      slot->type[k] = k < count ? uint32_t(objects[k]->type()) : 0;
      slot->handle[k] = k < count ? uint32_t(objects[k]->handle()) : 0;
      std::snprintf(slot->object[k], sizeof(slot->object[k]), "%s", k < count ? objects[k]->name().c_str() : "");
    }
    slot->timeout_ms = timeout ? int64_t(*timeout < 0 ? -int64_t(*timeout) / 10000 : 0) : -1;
    slot->since_ns.store(NowNs(), std::memory_order_release);
  }
  ~WaitMark() {
    if (slot) {
      slot->since_ns.store(0, std::memory_order_release);
      slot->cs = 0;
    }
  }
};
}  // namespace

// xeEnterCriticalSection, just before its full wait: which section, who owns it, and the game's call site.
extern "C" void RexSwitchNoteCritSec(uint32_t cs, uint32_t owner, int32_t lock, int32_t recursion, uint32_t lr) {
  uint32_t ignored = 0;
  WaitSlot* slot = CurrentSlot(&ignored);
  if (!slot) return;
  slot->cs_owner = owner;
  slot->cs_lock = lock;
  slot->cs_recursion = recursion;
  slot->cs_lr = lr;
  slot->cs = cs;
}

// MGR's main thread blocks in RtlEnterCriticalSection on the section whose address the game keeps at 0x83A022F0
// (sub_825550A8 -> sub_82589268): its words as the guest sees them.
extern "C" int RexSwitchCritSecDump(char* out, int size) {
  auto* memory = REX_KERNEL_MEMORY();
  if (!memory) return 0;
  const uint32_t cs = rex::byte_swap(*memory->TranslateVirtual<const uint32_t*>(0x83A022F0u));
  if (!cs) return std::snprintf(out, size_t(size), "critical section at [83A022F0]: null");
  const uint8_t* p = memory->TranslateVirtual<const uint8_t*>(cs);
  auto be32 = [p](int o) { return rex::byte_swap(*reinterpret_cast<const uint32_t*>(p + o)); };
  const int32_t lock_native = *reinterpret_cast<const int32_t*>(p + 0x10);
  return std::snprintf(out, size_t(size),
                       "critical section at [83A022F0] = %08X: header %08X %08X %08X %08X, lock count %d (native), "
                       "recursion %d, owner %08X",
                       cs, be32(0), be32(4), be32(8), be32(12), lock_native, int32_t(be32(0x14)), be32(0x18));
}

// The watch in switch_perf.cpp (StallWatch): the host bytes of that critical section, once the game has made it.
extern "C" const uint8_t* RexSwitchWatchedCs(uint32_t* guest) {
  auto* kernel = rex::system::kernel_state();
  if (!kernel) return nullptr;
  auto* memory = kernel->memory();
  if (!memory || !memory->virtual_membase()) return nullptr;
  const uint32_t cs = rex::byte_swap(*memory->TranslateVirtual<const uint32_t*>(0x83A022F0u));
  if (!cs) return nullptr;
  *guest = cs;
  return memory->TranslateVirtual<const uint8_t*>(cs);
}

// Temporary marks in the generated code (switch2 diagnosis of the hang before the first frame): the first three
// passes of each.
extern "C" void RexGuestMark(const char* what, unsigned value) {
  static const char* seen[64];
  static uint8_t counts[64];
  static std::atomic<int> lock{0};
  while (lock.exchange(1, std::memory_order_acquire)) {
  }
  int i = 0;
  for (; i < 64 && seen[i] && seen[i] != what; ++i) {
  }
  bool log = false;
  if (i < 64) {
    if (!seen[i]) seen[i] = what;
    if (counts[i] < 3) {
      ++counts[i];
      log = true;
    }
  }
  lock.store(0, std::memory_order_release);
  if (!log) return;
  char line[160];
  std::snprintf(line, sizeof(line), "guest: %s %08X", what, value);
  RexBootMark(line);
}

// XThread::Delay (KeDelayExecutionThread): a thread that polls with sleeps never waits a second on one object.
extern "C" void RexSwitchNoteSleep(uint32_t ms) {
  uint32_t lr = 0;
  WaitSlot* slot = CurrentSlot(&lr);
  if (!slot) return;
  slot->sleep_lr = lr;
  slot->sleep_ms = ms;
  slot->sleeps.fetch_add(1, std::memory_order_relaxed);
}

// Switch 2 (2026-12-15): the guest threads that slept (KeDelayExecutionThread) since the last call, for the profiler's
// 10-second report: in Blade Mode's heaviest scenes ~340 sleeps of ~1 ms a second appeared. Returns the length written.
extern "C" int RexSwitchSleepReport(char* out, int size) {
  int n = 0;
  if (size > 0) out[0] = 0;
  const uint32_t used = std::min(g_wait_slot_count.load(std::memory_order_relaxed), kWaitSlots);
  for (uint32_t i = 0; i < used && n < size - 1; ++i) {
    WaitSlot& s = g_wait_slots[i];
    const uint32_t sleeps = s.sleeps.load(std::memory_order_relaxed);
    if (sleeps == s.sleeps_logged) continue;
    const int w = std::snprintf(out + n, size_t(size - n), "%s%s %u (last %u ms, lr %08X)", n ? "; " : "", s.thread,
                                sleeps - s.sleeps_logged, s.sleep_ms, s.sleep_lr);
    if (w > 0) n += w;
    s.sleeps_logged = sleeps;
  }
  return std::min(n, size - 1);
}

// The threads waiting for more than a second, one entry each, and those that slept since the last report; returns
// the length written.
extern "C" int RexSwitchWaitReport(char* out, int size) {
  int n = 0;
  const uint64_t now = NowNs();
  const uint32_t used = std::min(g_wait_slot_count.load(std::memory_order_relaxed), kWaitSlots);
  for (uint32_t i = 0; i < used && n < size - 1; ++i) {
    WaitSlot& s = g_wait_slots[i];
    const uint32_t sleeps = s.sleeps.load(std::memory_order_relaxed);
    if (sleeps != s.sleeps_reported) {
      const int w = std::snprintf(out + n, size_t(size - n), "\n       %s (id %u) slept %u times (last %u ms, lr %08X)",
                                  s.thread, s.thread_id, sleeps - s.sleeps_reported, s.sleep_ms, s.sleep_lr);
      if (w > 0) n += w;
      s.sleeps_reported = sleeps;
      if (n >= size - 1) break;
    }
    const uint64_t since = s.since_ns.load(std::memory_order_acquire);
    if (!since || now - since < 1000000000ull) continue;
    int w = std::snprintf(out + n, size_t(size - n), "\n       %s (id %u, kthread %08X) waits %.0f s, lr %08X, %u object(s):", s.thread,
                          s.thread_id, s.guest_thread, double(now - since) / 1e9, s.lr, s.count);
    if (w > 0) n += w;
    for (uint32_t k = 0; k < s.count && k < 2 && n < size - 1; ++k) {
      w = std::snprintf(out + n, size_t(size - n), " type %u handle %08X \"%s\"", s.type[k], s.handle[k],
                        s.object[k]);
      if (w > 0) n += w;
    }
    if (s.cs && n < size - 1) {
      const char* owner = "no live thread";
      for (uint32_t j = 0; j < used; ++j) {
        if (g_wait_slots[j].guest_thread && g_wait_slots[j].guest_thread == s.cs_owner) {
          owner = g_wait_slots[j].thread[0] ? g_wait_slots[j].thread : "a thread without a name";
          break;
        }
      }
      w = std::snprintf(out + n, size_t(size - n),
                        " = critical section %08X (game call lr %08X), owner %08X (%s), lock count %d, recursion %d",
                        s.cs, s.cs_lr, s.cs_owner, owner, s.cs_lock, s.cs_recursion);
      if (w > 0) n += w;
    }
    if (s.timeout_ms >= 0 && n < size - 1) {
      w = std::snprintf(out + n, size_t(size - n), " (timeout %lld ms)", (long long)s.timeout_ms);
      if (w > 0) n += w;
    }
  }
  if (n >= size) n = size - 1;
  return n;
}
#define REX_SWITCH2_WAIT_MARK(objects, count, timeout) WaitMark rex_wait_mark_((objects), (count), (timeout))
#else
#define REX_SWITCH2_WAIT_MARK(objects, count, timeout) ((void)0)
#endif

namespace rex::system {

void ApplyGuestCoreLayoutAtWait();  // sa2-nx (2026-10-20): xthread.cpp, RexSetGuestThreadCoreLayout
// Switch 2 (2026-12-14): xthread.cpp, the hitch log's measure of the guest main thread's waits.
bool IsGuestMainThread();
void NoteGuestMainWait(uint64_t ns);
namespace {
struct GuestMainWaitTimer {
  bool on = IsGuestMainThread();
  std::chrono::steady_clock::time_point t0 = on ? std::chrono::steady_clock::now()
                                                : std::chrono::steady_clock::time_point{};
  ~GuestMainWaitTimer() {
    if (on)
      NoteGuestMainWait(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - t0).count()));
  }
};
}  // namespace

XObject::XObject(Type type) : kernel_state_(nullptr), pointer_ref_count_(1), type_(type) {
  handles_.reserve(10);
}

XObject::XObject(KernelState* kernel_state, Type type)
    : kernel_state_(kernel_state),
      type_(type),
      pointer_ref_count_(1),
      guest_object_ptr_(0),
      allocated_guest_object_(false) {
  handles_.reserve(10);

  // TODO: Assert kernel_state != nullptr in this constructor.
  if (kernel_state) {
    kernel_state->object_table()->AddHandle(this, nullptr);
  }
}

XObject::~XObject() {
  // TODO: these are being asserted true... find out why
  // assert_true(handles_.empty());
  // assert_zero(pointer_ref_count_);

  if (allocated_guest_object_) {
    uint32_t ptr = guest_object_ptr_ - sizeof(X_OBJECT_HEADER);
    auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(ptr);

    // Free the object creation info
    if (header->object_type_ptr) {
      memory()->SystemHeapFree(header->object_type_ptr);
    }

    memory()->SystemHeapFree(ptr);
  }
}

rex::Runtime* XObject::emulator() const {
  return kernel_state_->emulator_;
}
KernelState* XObject::kernel_state() const {
  return kernel_state_;
}
rex::memory::Memory* XObject::memory() const {
  return kernel_state_->memory();
}

XObject::Type XObject::type() const {
  return type_;
}

void XObject::RetainHandle() {
  kernel_state_->object_table()->RetainHandle(handles_[0]);
}

bool XObject::ReleaseHandle() {
  // FIXME: Return true when handle is actually released.
  return kernel_state_->object_table()->ReleaseHandle(handles_[0]) == X_STATUS_SUCCESS;
}

X_STATUS XObject::Delete() {
  if (kernel_state_ == nullptr) {
    // Fake return value for api-scanner
    return X_STATUS_SUCCESS;
  } else {
    if (!name_.empty()) {
      kernel_state_->object_table()->RemoveNameMapping(name_);
    }
    return kernel_state_->object_table()->RemoveHandle(handles_[0]);
  }
}

bool XObject::SaveObject(stream::ByteStream* stream) {
  stream->Write<uint32_t>(allocated_guest_object_);
  stream->Write<uint32_t>(guest_object_ptr_);

  stream->Write(uint32_t(handles_.size()));
  stream->Write(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  return true;
}

bool XObject::RestoreObject(stream::ByteStream* stream) {
  allocated_guest_object_ = stream->Read<uint32_t>() > 0;
  guest_object_ptr_ = stream->Read<uint32_t>();

  handles_.resize(stream->Read<uint32_t>());
  stream->Read(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  // Restore our pointer to our handles in the object table.
  for (size_t i = 0; i < handles_.size(); i++) {
    kernel_state_->object_table()->RestoreHandle(handles_[i], this);
  }

  return true;
}

object_ref<XObject> XObject::Restore(KernelState* kernel_state, Type type,
                                     stream::ByteStream* stream) {
  switch (type) {
    case Type::Enumerator:
      break;
    case Type::Event:
      return XEvent::Restore(kernel_state, stream);
    case Type::File:
      return XFile::Restore(kernel_state, stream);
    case Type::IOCompletion:
      break;
    case Type::Module:
      return XModule::Restore(kernel_state, stream);
    case Type::Mutant:
      return XMutant::Restore(kernel_state, stream);
    case Type::NotifyListener:
      return XNotifyListener::Restore(kernel_state, stream);
    case Type::Semaphore:
      return XSemaphore::Restore(kernel_state, stream);
    case Type::Session:
      break;
    case Type::Socket:
      break;
    case Type::SymbolicLink:
      return XSymbolicLink::Restore(kernel_state, stream);
    case Type::Thread:
      return XThread::Restore(kernel_state, stream);
    case Type::Timer:
      break;
    case Type::Undefined:
      break;
  }

  assert_always("No restore handler exists for this object!");
  return nullptr;
}

void XObject::SetAttributes(uint32_t obj_attributes_ptr) {
  if (!obj_attributes_ptr) {
    return;
  }

  auto name = util::TranslateAnsiStringAddress(
      memory(),
      memory::load_and_swap<uint32_t>(memory()->TranslateVirtual(obj_attributes_ptr + 4)));
  if (!name.empty()) {
    name_ = std::string(name);
    kernel_state_->object_table()->AddNameMapping(name_, handles_[0]);
  }
}

uint32_t XObject::TimeoutTicksToMs(int64_t timeout_ticks) {
  if (timeout_ticks > 0) {
    // Absolute time, based on January 1, 1601.
    // TODO(benvanik): convert time to relative time.
    assert_always();
    return 0;
  } else if (timeout_ticks < 0) {
    // Relative time.
    return (uint32_t)(-timeout_ticks / 10000);  // Ticks -> MS
  } else {
    return 0;
  }
}

X_STATUS XObject::Wait(uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                       uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();  // sa2-nx (2026-10-20)
  GuestMainWaitTimer main_wait_timer;  // Switch 2 (2026-12-14): the hitch log
  REX_SYS_CENSUS(rex::syscount::kCensusWait, 1);
  auto wait_handle = GetWaitHandle();
  if (!wait_handle) {
    // Object doesn't support waiting.
    return X_STATUS_SUCCESS;
  }

  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  XThread::CheckTitleTermination();
  XObject* self = this;
  REX_SWITCH2_WAIT_MARK(&self, 1, opt_timeout);
  auto result = rex::thread::Wait(wait_handle, alertable ? true : false, timeout_ms);
  XThread::CheckTitleTermination();
  switch (result) {
    case rex::thread::WaitResult::kSuccess:
      WaitCallback();
      return X_STATUS_SUCCESS;
    case rex::thread::WaitResult::kUserCallback:
      // Or X_STATUS_ALERTED?
      return X_STATUS_USER_APC;
    case rex::thread::WaitResult::kTimeout:
      rex::thread::MaybeYield();
      return X_STATUS_TIMEOUT;
    default:
    case rex::thread::WaitResult::kAbandoned:
    case rex::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

X_STATUS XObject::SignalAndWait(XObject* signal_object, XObject* wait_object, uint32_t wait_reason,
                                uint32_t processor_mode, uint32_t alertable,
                                uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();  // sa2-nx (2026-10-20)
  GuestMainWaitTimer main_wait_timer;  // Switch 2 (2026-12-14): the hitch log
  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  REX_SWITCH2_WAIT_MARK(&wait_object, 1, opt_timeout);
  auto result =
      rex::thread::SignalAndWait(signal_object->GetWaitHandle(), wait_object->GetWaitHandle(),
                                 alertable ? true : false, timeout_ms);
  switch (result) {
    case rex::thread::WaitResult::kSuccess:
      wait_object->WaitCallback();
      return X_STATUS_SUCCESS;
    case rex::thread::WaitResult::kUserCallback:
      // Or X_STATUS_ALERTED?
      return X_STATUS_USER_APC;
    case rex::thread::WaitResult::kTimeout:
      rex::thread::MaybeYield();
      return X_STATUS_TIMEOUT;
    default:
    case rex::thread::WaitResult::kAbandoned:
    case rex::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

X_STATUS XObject::WaitMultiple(uint32_t count, XObject** objects, uint32_t wait_type,
                               uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                               uint64_t* opt_timeout) {
  ApplyGuestCoreLayoutAtWait();  // sa2-nx (2026-10-20)
  GuestMainWaitTimer main_wait_timer;  // Switch 2 (2026-12-14): the hitch log
  std::vector<rex::thread::WaitHandle*> wait_handles(count);
  for (size_t i = 0; i < count; ++i) {
    wait_handles[i] = objects[i]->GetWaitHandle();
    assert_not_null(wait_handles[i]);
  }

  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  XThread::CheckTitleTermination();
  REX_SWITCH2_WAIT_MARK(objects, count, opt_timeout);
  if (wait_type) {
    auto result =
        rex::thread::WaitAny(std::move(wait_handles), alertable ? true : false, timeout_ms);
    XThread::CheckTitleTermination();
    switch (result.first) {
      case rex::thread::WaitResult::kSuccess:
        objects[result.second]->WaitCallback();

        return X_STATUS(result.second);
      case rex::thread::WaitResult::kUserCallback:
        // Or X_STATUS_ALERTED?
        return X_STATUS_USER_APC;
      case rex::thread::WaitResult::kTimeout:
        rex::thread::MaybeYield();
        return X_STATUS_TIMEOUT;
      default:
      case rex::thread::WaitResult::kAbandoned:
        return X_STATUS(X_STATUS_ABANDONED_WAIT_0 + result.second);
      case rex::thread::WaitResult::kFailed:
        return X_STATUS_UNSUCCESSFUL;
    }
  } else {
    auto result =
        rex::thread::WaitAll(std::move(wait_handles), alertable ? true : false, timeout_ms);
    XThread::CheckTitleTermination();
    switch (result) {
      case rex::thread::WaitResult::kSuccess:
        for (uint32_t i = 0; i < count; i++) {
          objects[i]->WaitCallback();
        }

        return X_STATUS_SUCCESS;
      case rex::thread::WaitResult::kUserCallback:
        // Or X_STATUS_ALERTED?
        return X_STATUS_USER_APC;
      case rex::thread::WaitResult::kTimeout:
        rex::thread::MaybeYield();
        return X_STATUS_TIMEOUT;
      default:
      case rex::thread::WaitResult::kAbandoned:
      case rex::thread::WaitResult::kFailed:
        return X_STATUS_ABANDONED_WAIT_0;
    }
  }
}

uint8_t* XObject::CreateNative(uint32_t size) {
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();

  uint32_t total_size = size + sizeof(X_OBJECT_HEADER);

  auto mem = memory()->SystemHeapAlloc(total_size);
  if (!mem) {
    // Out of memory!
    return nullptr;
  }

  allocated_guest_object_ = true;
  memory()->Zero(mem, total_size);
  SetNativePointer(mem + sizeof(X_OBJECT_HEADER), true);

  auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(mem);

  auto object_type = memory()->SystemHeapAlloc(sizeof(X_OBJECT_TYPE));
  if (object_type) {
    // Set it up in the header.
    // Some kernel method is accessing this struct and dereferencing a member
    // @ offset 0x14
    header->object_type_ptr = object_type;
  }

  return memory()->TranslateVirtual(guest_object_ptr_);
}

void XObject::SetNativePointer(uint32_t native_ptr, bool uninitialized) {
  auto global_lock = rex::thread::global_critical_region::AcquireDirect();

  // If hit: We've already setup the native ptr with CreateNative!
  assert_zero(guest_object_ptr_);

  auto header = kernel_state_->memory()->TranslateVirtual<X_DISPATCH_HEADER*>(native_ptr);

  // Memory uninitialized, so don't bother with the check.
  if (!uninitialized) {
    assert_true(!(header->wait_list_blink & 0x1));
  }

  // Stash pointer in struct.
  // FIXME: This assumes the object has a dispatch header (some don't!)
  StashHandle(header, handle());

  guest_object_ptr_ = native_ptr;
}

object_ref<XObject> XObject::GetNativeObject(KernelState* kernel_state, void* native_ptr,
                                             int32_t as_type) {
  assert_not_null(native_ptr);
  REX_SYS_CENSUS(rex::syscount::kCensusNativeObject, 1);

  // Unfortunately the XDK seems to inline some KeInitialize calls, meaning
  // we never see it and just randomly start getting passed events/timers/etc.
  // Luckily it seems like all other calls (Set/Reset/Wait/etc) are used and
  // we don't have to worry about PPC code poking the struct. Because of that,
  // we init on first use, store our handle in the struct, and dereference it
  // each time.
  // We identify this by setting wait_list_flink to a magic value. When set,
  // wait_list_blink will hold a handle to our object.

  auto global_lock = AcquireGlobalSpin(rex::thread::global_critical_region::mutex());

  auto header = reinterpret_cast<X_DISPATCH_HEADER*>(native_ptr);

  if (as_type == -1) {
    as_type = header->type;
  }

  if (header->wait_list_flink == kXObjSignature) {
    // Already initialized.
    // TODO: assert if the type of the object != as_type
    uint32_t handle = header->wait_list_blink;
    auto object = kernel_state->object_table()->LookupObject<XObject>(handle);

    // TODO(benvanik): assert nothing has been changed in the struct.
    return object;
  } else {
    // First use, create new.
    // https://www.nirsoft.net/kernel_struct/vista/KOBJECTS.html
    XObject* object = nullptr;
    switch (as_type) {
      case 0:  // EventNotificationObject
      case 1:  // EventSynchronizationObject
      {
        auto ev = new XEvent(kernel_state);
        ev->InitializeNative(native_ptr, header);
        object = ev;
      } break;
      case 2:  // MutantObject
      {
        auto mutant = new XMutant(kernel_state);
        mutant->InitializeNative(native_ptr, header);
        object = mutant;
      } break;
      case 5:  // SemaphoreObject
      {
        auto sem = new XSemaphore(kernel_state);
        auto success = sem->InitializeNative(native_ptr, header);
        // Can't report failure to the guest at late initialization:
        assert_true(success);
        object = sem;
      } break;
      case 3:   // ProcessObject
      case 4:   // QueueObject
      case 6:   // ThreadObject
      case 7:   // GateObject
      case 8:   // TimerNotificationObject
      case 9:   // TimerSynchronizationObject
      case 18:  // ApcObject
      case 19:  // DpcObject
      case 20:  // DeviceQueueObject
      case 21:  // EventPairObject
      case 22:  // InterruptObject
      case 23:  // ProfileObject
      case 24:  // ThreadedDpcObject
      default:
        assert_always();
        return NULL;
    }

    // Stash pointer in struct.
    // FIXME: This assumes the object contains a dispatch header (some don't!)
    StashHandle(header, object->handle());

    return object_ref<XObject>(object);
  }
}

}  // namespace rex::system
