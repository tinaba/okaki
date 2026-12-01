# Overlay triplet for CI only (engine gate disk/time budget).
# Identical to x64-windows except that vcpkg ports are built Release-only,
# halving the gRPC/protobuf build-tree disk footprint and wall time on the
# hosted Windows runner. The engine itself is built Release to match CRT
# linkage (a Debug engine against Release-only ports is an ABI mismatch).
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_BUILD_TYPE release)
