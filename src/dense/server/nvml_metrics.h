#pragma once

// Runtime NVML bridge for the monitor's per-GPU cards. NVML is loaded with dlopen at first use
// (libnvidia-ml.so.1), so the server neither links nor requires it: on a host without the
// NVIDIA driver library every query simply returns "unavailable" and the page hides the cards.
// All functions are cheap (microseconds) and safe to call from the metrics handler on every
// poll; the device handles are cached after the first successful init.

#include <cstdint>
#include <string>
#include <vector>

namespace axd::server {

struct GpuMetricSample {
  int device = -1;
  std::string name;
  bool ok = false;
  // Utilization
  double utilization_percent = 0.0;   // SM compute utilization, %
  double memory_utilization_percent = 0.0;  // frame-buffer utilization, %
  // Memory
  std::uint64_t memory_total_bytes = 0;
  std::uint64_t memory_used_bytes = 0;
  // Thermal / power
  double temperature_celsius = 0.0;
  double power_watts = 0.0;
  double power_limit_watts = 0.0;
  // Clocks
  double sm_clock_mhz = 0.0;
  double memory_clock_mhz = 0.0;
};

// Number of NVIDIA devices NVML sees (0 when the library or driver is unavailable).
int nvml_device_count();

// Samples for every device, in NVML index order. Empty when NVML is unavailable.
std::vector<GpuMetricSample> nvml_sample_all();

// GPU name of device <index>, or "" when unavailable.
std::string nvml_device_name(int index);

} // namespace axd::server
