# VoltaXceed fork profile (NVIDIA Volta sm_70 · MoE + Dense)
set(CX_BRAND_NAME "VoltaXceed")
set(CX_BRAND_SLUG "voltaxceed")
# The release version comes from the VERSION file at the repo root (ninfer-v100xN scheme:
# version/changes/last_change, bumped by scripts/bump-version.sh); CMakeLists.txt parses it
# into CX_FORK_VERSION. Do not hardcode it here.
set(CX_ARCH_PACKS "volta;portable" CACHE STRING "Active architecture packs")
set(CX_MODEL_SCOPE "all" CACHE STRING "Model scope")
if(NOT DEFINED CX_CUDA_ARCH AND NOT DEFINED VX_CUDA_ARCH AND NOT DEFINED VX_CUDA_ARCHS AND NOT CX_NATIVE_ARCH AND NOT VX_NATIVE_ARCH)
  set(CX_CUDA_ARCH "70-real")
endif()
