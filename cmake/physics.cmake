# Jolt Physics. Only its library: no samples, no debug drawing, no profiler, no compute shaders.
option(LUCID_PHYSICS_AVX2 "Physics needs a processor with AVX2, else SSE 4.2 is enough" OFF)
option(LUCID_PHYSICS_DETERMINISTIC "The same result with every compiler, system and processor" ON)

foreach(name USE_AVX USE_AVX2 USE_LZCNT USE_TZCNT USE_F16C USE_FMADD)
    set(${name} ${LUCID_PHYSICS_AVX2} CACHE BOOL "" FORCE)
endforeach()
foreach(name INTERPROCEDURAL_OPTIMIZATION FLOATING_POINT_EXCEPTIONS_ENABLED GENERATE_DEBUG_SYMBOLS OVERRIDE_CXX_FLAGS ENABLE_ALL_WARNINGS DEBUG_RENDERER_IN_DEBUG_AND_RELEASE
    PROFILER_IN_DEBUG_AND_RELEASE ENABLE_OBJECT_STREAM ENABLE_INSTALL JPH_USE_DX12 JPH_USE_VK JPH_USE_MTL JPH_USE_CPU_COMPUTE)
    set(${name} OFF CACHE BOOL "" FORCE)
endforeach()
set(CROSS_PLATFORM_DETERMINISTIC ${LUCID_PHYSICS_DETERMINISTIC} CACHE BOOL "" FORCE)

# the sanitizers and fuzzers also want to know about wrong calls
set(USE_ASSERTS OFF)
if(NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    set(USE_ASSERTS ON)
endif()
set(USE_ASSERTS ${USE_ASSERTS} CACHE BOOL "" FORCE)

FetchContent_Declare(jolt
    URL https://github.com/jrouwe/JoltPhysics/archive/refs/tags/v5.7.0.tar.gz
    URL_HASH SHA256=9a0a405f2375dc4bd9f72486c56e1cbc7794c6a62e42fc48fadea45dfc93dacc
    SOURCE_SUBDIR Build)
FetchContent_MakeAvailable(jolt)
