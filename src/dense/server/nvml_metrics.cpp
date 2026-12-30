#include "server/nvml_metrics.h"

#include <dlfcn.h>

#include <mutex>

#if defined(__linux__)

namespace axd::server {
namespace {

// The NVML ABI is versioned by function suffix (_v2); the structs below mirror the public
// nvml headers closely enough for the queries the monitor makes. Handles stay opaque.
struct NvmlUtilization { unsigned gpu; unsigned memory; };
struct NvmlMemory { std::uint64_t total; std::uint64_t free; std::uint64_t used; };

using FnInit = int (*)();
using FnShutdown = int (*)();
using FnGetCount = int (*)(unsigned*);
using FnGetHandle = int (*)(unsigned, void**);
using FnGetName = int (*)(void*, char*, unsigned);
using FnGetUtil = int (*)(void*, NvmlUtilization*);
using FnGetMem = int (*)(void*, NvmlMemory*);
using FnGetTemp = int (*)(void*, int, unsigned*);
using FnGetPower = int (*)(void*, unsigned*);
using FnGetPowerLimit = int (*)(void*, unsigned*);
using FnGetClock = int (*)(void*, int, unsigned*);

struct NvmlLib {
  void* handle = nullptr;
  bool init_tried = false;
  bool init_ok = false;
  FnGetCount get_count = nullptr;
  FnGetHandle get_handle = nullptr;
  FnGetName get_name = nullptr;
  FnGetUtil get_util = nullptr;
  FnGetMem get_mem = nullptr;
  FnGetTemp get_temp = nullptr;
  FnGetPower get_power = nullptr;
  FnGetPowerLimit get_power_limit = nullptr;
  FnGetClock get_clock = nullptr;
  std::mutex mu;
};

NvmlLib& lib() {
  static NvmlLib l;
  return l;
}

template <typename Fn>
Fn sym(NvmlLib& l, const char* name) {
  return reinterpret_cast<Fn>(dlsym(l.handle, name));
}

void ensure_init() {
  NvmlLib& l = lib();
  std::lock_guard<std::mutex> lk(l.mu);
  if (l.init_tried) return;
  l.init_tried = true;
  l.handle = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_GLOBAL);
  if (!l.handle) l.handle = dlopen("libnvidia-ml.so", RTLD_NOW | RTLD_GLOBAL);
  if (!l.handle) return;
  auto fn_init = sym<FnInit>(l, "nvmlInit_v2");
  if (!fn_init) fn_init = sym<FnInit>(l, "nvmlInit");
  if (!fn_init || fn_init() != 0) { dlclose(l.handle); l.handle = nullptr; return; }
  l.get_count = sym<FnGetCount>(l, "nvmlDeviceGetCount_v2");
  l.get_handle = sym<FnGetHandle>(l, "nvmlDeviceGetHandleByIndex_v2");
  l.get_name = sym<FnGetName>(l, "nvmlDeviceGetName");
  l.get_util = sym<FnGetUtil>(l, "nvmlDeviceGetUtilizationRates");
  l.get_mem = sym<FnGetMem>(l, "nvmlDeviceGetMemoryInfo");
  l.get_temp = sym<FnGetTemp>(l, "nvmlDeviceGetTemperature");
  l.get_power = sym<FnGetPower>(l, "nvmlDeviceGetPowerUsage");
  l.get_power_limit = sym<FnGetPowerLimit>(l, "nvmlDeviceGetEnforcedPowerLimit");
  l.get_clock = sym<FnGetClock>(l, "nvmlDeviceGetClockInfo");
  l.init_ok = l.get_count && l.get_handle && l.get_util && l.get_mem;
  if (!l.init_ok) { dlclose(l.handle); l.handle = nullptr; }
}

void* handle_of(int index) {
  NvmlLib& l = lib();
  ensure_init();
  if (!l.init_ok) return nullptr;
  void* dev = nullptr;
  if (l.get_handle(static_cast<unsigned>(index), &dev) != 0) return nullptr;
  return dev;
}

} // namespace

int nvml_device_count() {
  NvmlLib& l = lib();
  ensure_init();
  if (!l.init_ok) return 0;
  unsigned n = 0;
  if (l.get_count(&n) != 0) return 0;
  return static_cast<int>(n);
}

std::vector<GpuMetricSample> nvml_sample_all() {
  std::vector<GpuMetricSample> out;
  const int n = nvml_device_count();
  out.reserve(static_cast<size_t>(n > 0 ? n : 0));
  for (int i = 0; i < n; ++i) {
    void* dev = handle_of(i);
    if (!dev) continue;
    NvmlLib& l = lib();
    GpuMetricSample s;
    s.device = i;
    s.ok = true;
    if (l.get_name) {
      char name[96] = {};
      if (l.get_name(dev, name, sizeof(name)) == 0) s.name = name;
    }
    NvmlUtilization util{};
    if (l.get_util(dev, &util) == 0) {
      s.utilization_percent = static_cast<double>(util.gpu);
      s.memory_utilization_percent = static_cast<double>(util.memory);
    }
    NvmlMemory mem{};
    if (l.get_mem(dev, &mem) == 0) {
      s.memory_total_bytes = mem.total;
      s.memory_used_bytes = mem.used;
    }
    unsigned t = 0;
    // NVML_TEMPERATURE_GPU == 0
    if (l.get_temp && l.get_temp(dev, 0, &t) == 0) s.temperature_celsius = static_cast<double>(t);
    unsigned mw = 0;
    if (l.get_power && l.get_power(dev, &mw) == 0) s.power_watts = static_cast<double>(mw) / 1000.0;
    unsigned lim = 0;
    if (l.get_power_limit && l.get_power_limit(dev, &lim) == 0)
      s.power_limit_watts = static_cast<double>(lim) / 1000.0;
    // NVML_CLOCK_SM == 1, NVML_CLOCK_MEM == 2
    unsigned c = 0;
    if (l.get_clock && l.get_clock(dev, 1, &c) == 0) s.sm_clock_mhz = static_cast<double>(c);
    if (l.get_clock && l.get_clock(dev, 2, &c) == 0) s.memory_clock_mhz = static_cast<double>(c);
    out.push_back(std::move(s));
  }
  return out;
}

std::string nvml_device_name(int index) {
  void* dev = handle_of(index);
  if (!dev) return "";
  NvmlLib& l = lib();
  if (!l.get_name) return "";
  char name[96] = {};
  if (l.get_name(dev, name, sizeof(name)) != 0) return "";
  return name;
}

} // namespace axd::server

#else  // !__linux__

namespace axd::server {

int nvml_device_count() { return 0; }
std::vector<GpuMetricSample> nvml_sample_all() { return {}; }
std::string nvml_device_name(int) { return ""; }

} // namespace axd::server

#endif
