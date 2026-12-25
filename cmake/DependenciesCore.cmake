# Libraries the engine core needs (also the dedicated server).
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

# Helper: download only (no add_subdirectory) - for header-only libs or ones we compile ourselves.
macro(me_fetch_sources name url)
    FetchContent_Declare(${name} URL ${url} SOURCE_SUBDIR __no_cmake__)
    FetchContent_MakeAvailable(${name})
endmacro()

# Single files of a repository (its archive has far more than is used), checked by their SHA-256: they land in <name>'s folder
# of the build's downloads. The variable <name>_SOURCE_DIR says where; cmake/Sdk.cmake installs the LICENSE among them.
#   me_fetch_files(<name> <address of the folder> <path>=<sha256> ...)
# GitHub sometimes refuses single files for a moment (many builds behind one address, as on CI): tried again, later each time.
function(me_fetch_file url destination hash)
    if(EXISTS ${destination})
        file(SHA256 ${destination} _actual)
        if(_actual STREQUAL hash)
            return()
        endif()
    endif()
    foreach(_wait 2 5 15 30 60 0)
        file(DOWNLOAD ${url} ${destination} STATUS _status TLS_VERIFY ON INACTIVITY_TIMEOUT 30)
        list(GET _status 0 _code)
        if(_code EQUAL 0)
            file(SHA256 ${destination} _actual)
            if(NOT _actual STREQUAL hash)
                file(REMOVE ${destination})
                message(FATAL_ERROR "${url}: the SHA-256 is ${_actual}, expected ${hash}")
            endif()
            return()
        endif()
        file(REMOVE ${destination})
        if(_wait)
            message(STATUS "${url}: ${_status}, trying again in ${_wait} s")
            execute_process(COMMAND ${CMAKE_COMMAND} -E sleep ${_wait})
        endif()
    endforeach()
    message(FATAL_ERROR "${url}: cannot be downloaded (${_status})")
endfunction()

macro(me_fetch_files name url)
    set(${name}_SOURCE_DIR ${CMAKE_BINARY_DIR}/_deps/${name}-files)
    foreach(_entry ${ARGN})
        string(REPLACE "=" ";" _entry "${_entry}")
        list(GET _entry 0 _file)
        list(GET _entry 1 _hash)
        get_filename_component(_file_name ${_file} NAME)
        me_fetch_file(${url}/${_file} ${${name}_SOURCE_DIR}/${_file_name} ${_hash})
    endforeach()
    set_property(GLOBAL APPEND PROPERTY ME_FETCHED_FILES "${name}|${${name}_SOURCE_DIR}")
endmacro()

# --- nlohmann/json: scenes, prefabs, project files, .meta files ----------------------------
FetchContent_Declare(nlohmann_json URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz)
FetchContent_MakeAvailable(nlohmann_json)

# --- zstd: compression of content packages (.mepak), shared with the web probe -----------
include(${CMAKE_CURRENT_LIST_DIR}/DependenciesZstd.cmake)

# --- bcdec: unpacks compressed textures (me.rendering): for devices that cannot sample them and code that looks at texels
me_fetch_sources(bcdec https://github.com/iOrange/bcdec/archive/80859ed3b7afb1c527a2a99d70c61457bea72d0c.tar.gz)

# --- meshoptimizer: simplified copies of meshes, at import and for meshes made in code. Only the parts that are used are
# compiled.
me_fetch_sources(meshoptimizer https://github.com/zeux/meshoptimizer/archive/refs/tags/v1.3.tar.gz)
add_library(me_meshoptimizer STATIC
    ${meshoptimizer_SOURCE_DIR}/src/allocator.cpp
    ${meshoptimizer_SOURCE_DIR}/src/simplifier.cpp
    ${meshoptimizer_SOURCE_DIR}/src/tangentspace.cpp
    ${meshoptimizer_SOURCE_DIR}/src/vcacheoptimizer.cpp)
target_include_directories(me_meshoptimizer SYSTEM PUBLIC ${meshoptimizer_SOURCE_DIR}/src)
# hidden on ELF platforms, position independent for the package's library
set_target_properties(me_meshoptimizer PROPERTIES CXX_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(me_meshoptimizer PRIVATE /w)
else()
    target_compile_options(me_meshoptimizer PRIVATE -w)
endif()

# --- ENet6: UDP transport for the game server and client (reliable + unreliable channels) ----
# A maintained fork of ENet 1.3 (the same protocol on the wire) with IPv6: ENet itself is IPv4 only. The commit is
# v6.1.4 plus a fix for peers that time out while they are being disconnected.
FetchContent_Declare(enet6
    URL https://github.com/SirLynix/enet6/archive/32db48da2a4d79e937027f925b4ecacd3c0d6b18.tar.gz
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(enet6)
set(_enet ${enet6_SOURCE_DIR}/src)
add_library(me_enet STATIC
    ${_enet}/address.c ${_enet}/callbacks.c ${_enet}/compress.c ${_enet}/host.c ${_enet}/list.c ${_enet}/packet.c
    ${_enet}/peer.c ${_enet}/protocol.c ${_enet}/unix.c ${_enet}/win32.c)
target_include_directories(me_enet SYSTEM PUBLIC ${enet6_SOURCE_DIR}/include)
if(WIN32)
    target_link_libraries(me_enet PUBLIC ws2_32 winmm)
    target_compile_definitions(me_enet PRIVATE _WINSOCK_DEPRECATED_NO_WARNINGS)
    # C5287: its enum | enum flags (third-party code)
    target_compile_options(me_enet PRIVATE $<$<C_COMPILER_ID:MSVC>:/wd5287>)
else()
    target_compile_definitions(me_enet PRIVATE HAS_SOCKLEN_T=1 HAS_FCNTL=1 HAS_POLL=1 HAS_GETADDRINFO=1 HAS_GETNAMEINFO=1
                                               HAS_INET_PTON=1 HAS_INET_NTOP=1 HAS_MSGHDR_FLAGS=1)
    # its unix.c passes int* where POSIX has socklen_t* (the same size everywhere)
    target_compile_options(me_enet PRIVATE -Wno-pointer-sign)
endif()

# --- Monocypher: encryption of connections (package me.net.enet: X25519, EdDSA, XChaCha20-Poly1305, BLAKE2b) -------
# and signed packages (me.core: Ed25519 with SHA-512 from optional/monocypher-ed25519.c, me/packages/PackageSigning.h).
# Two C files, CC0 / BSD-2-Clause. Static, position independent and hidden: each library that links it has its own copy.
FetchContent_Declare(monocypher
    URL https://github.com/LoupVaillant/Monocypher/archive/refs/tags/4.0.3.tar.gz
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(monocypher)
add_library(me_monocypher STATIC ${monocypher_SOURCE_DIR}/src/monocypher.c ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c)
target_include_directories(me_monocypher SYSTEM PUBLIC ${monocypher_SOURCE_DIR}/src)
set_target_properties(me_monocypher PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
if(WIN32)
    target_link_libraries(me_monocypher PUBLIC bcrypt)  # BCryptGenRandom (me/net/SecureChannel.h: secureRandom; PackageSigning.cpp)
endif()

# --- Jolt Physics: rigid bodies, collisions, character controller (server and client) -------
# Only the CPU physics library: no GPU compute, debug renderer, profiler or object streams.
# CROSS_PLATFORM_DETERMINISTIC: the same inputs give the same results on every machine, which
# keeps client-side prediction of the player's character in step with the server.
set(USE_STATIC_MSVC_RUNTIME_LIBRARY OFF CACHE BOOL "" FORCE)  # same CRT as the rest of the engine
set(CROSS_PLATFORM_DETERMINISTIC ON CACHE BOOL "" FORCE)
set(INTERPROCEDURAL_OPTIMIZATION OFF CACHE BOOL "" FORCE)
set(ENABLE_ALL_WARNINGS OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(ENABLE_OBJECT_STREAM OFF CACHE BOOL "" FORCE)
set(GENERATE_DEBUG_SYMBOLS OFF CACHE BOOL "" FORCE)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF CACHE BOOL "" FORCE)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF CACHE BOOL "" FORCE)
set(JPH_USE_DX12 OFF CACHE BOOL "" FORCE)
set(JPH_USE_VK OFF CACHE BOOL "" FORCE)
set(JPH_USE_MTL OFF CACHE BOOL "" FORCE)
set(JPH_USE_CPU_COMPUTE OFF CACHE BOOL "" FORCE)
set(JPH_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(CPP_RTTI_ENABLED ON CACHE BOOL "" FORCE)  # the engine uses RTTI and derives from Jolt classes
# Double precision positions (JPH_DOUBLE_PRECISION) for worlds of any size: with me::WorldPosition in
# Transform, physics is as exact 1000 km from the origin as at it (docs/design/far-worlds.md). Off: bodies far away move
# in the steps of a float; for a build of your own that only makes small maps. It changes Jolt's ABI: rebuild everything.
# (Until 0.7.0 the option was ME_PHYSICS_DOUBLE_PRECISION, off by default: build folders remember that value, so the new
# default has a name of its own.)
option(ME_PHYSICS_EXACT_POSITIONS "Jolt Physics with double precision positions (JPH_DOUBLE_PRECISION)" ON)
unset(ME_PHYSICS_DOUBLE_PRECISION CACHE)
set(DOUBLE_PRECISION ${ME_PHYSICS_EXACT_POSITIONS} CACHE BOOL "" FORCE)
FetchContent_Declare(jolt
    URL https://github.com/jrouwe/JoltPhysics/archive/refs/tags/v5.7.0.tar.gz
    SOURCE_SUBDIR Build)
FetchContent_MakeAvailable(jolt)

# A soft body's constraints are solved one after another along directions that change meanwhile, which leaves a little angular
# momentum behind, always the same way: a balloon starts to spin by itself and rolls off (60 rad/s at 3000 Pa). Nothing inside
# a body can turn it, so what the constraints added is taken out again, before contacts. (softbody_tests: free)
set(_soft "${jolt_SOURCE_DIR}/Jolt/Physics/SoftBody/SoftBodyMotionProperties.cpp")
file(READ "${_soft}" _soft_code)
set(_soft_at "	float vertex_radius = mVertexRadius;
	for (Vertex &v : mVertices)
		if (v.mInvMass > 0.0f)
		{
			// Remember previous velocity for restitution calculations")
set(_soft_fix [[
	// Multi Engine: keep the angular momentum (cmake/DependenciesCore.cmake)
	if (mSettings->mSkinnedConstraints.empty())
	{
		float me_mass = 0.0f;
		Vec3 me_center = Vec3::sZero();
		bool me_free = true;
		for (const Vertex &v : mVertices)
		{
			if (v.mInvMass <= 0.0f)
			{
				me_free = false;
				break;
			}
			float m = 1.0f / v.mInvMass;
			me_mass += m;
			me_center += m * v.mPreviousPosition;
		}
		if (me_free && me_mass > 0.0f)
		{
			me_center /= me_mass;
			Vec3 me_added = Vec3::sZero();
			Mat44 me_inertia = Mat44::sZero();
			for (const Vertex &v : mVertices)
			{
				// The velocity is still the one from before the constraints
				float m = 1.0f / v.mInvMass;
				Vec3 r = v.mPreviousPosition - me_center;
				me_added += m * r.Cross(v.mPosition - v.mPreviousPosition - v.mVelocity * dt);
				Mat44 spin = Mat44::sCrossProduct(r);
				me_inertia += m * (spin * spin.Transposed3x3());
			}
			me_inertia.SetColumn4(3, Vec4(0, 0, 0, 1));
			Mat44 me_inverse;
			if (me_inverse.SetInversed3x3(me_inertia))
			{
				Vec3 me_turn = me_inverse.Multiply3x3(me_added);
				for (Vertex &v : mVertices)
					v.mPosition -= me_turn.Cross(v.mPreviousPosition - me_center);
			}
		}
	}

]])
if(NOT _soft_code MATCHES "Multi Engine: keep the angular momentum")  # (once, as above)
    string(REPLACE "${_soft_at}" "${_soft_fix}${_soft_at}" _soft_fixed "${_soft_code}")
    if(_soft_fixed STREQUAL _soft_code)
        message(FATAL_ERROR "Jolt's SoftBodyMotionProperties.cpp changed: check whether it still needs the fix in cmake/DependenciesCore.cmake")
    endif()
    file(WRITE "${_soft}" "${_soft_fixed}")
endif()

# Jobs that the thread waiting for a step has run itself stay in the queue of the thread pool until a worker wakes up and drops
# them. Many short steps in a row (4000 Hz: 134 in a tick) use up all the jobs before that: an assertion in Debug, a wait of
# 0.1 ms otherwise. Making a job drops the finished ones at the front of the queue first. Jolt has the same since 5.7.0
# (commit 78f09c1c, #2244): remove this with the next version. (physics_tests: forces, impulses, speeds, explosions)
set(_pool "${jolt_SOURCE_DIR}/Jolt/Core/JobSystemThreadPool")
file(READ "${_pool}.cpp" _pool_code)
file(READ "${_pool}.h" _pool_header)
if(NOT _pool_code MATCHES "Multi Engine: drop the finished jobs")  # (once, as above)
    string(REPLACE [[
		JPH_ASSERT(false, "No jobs available!");
]] [[
		// Multi Engine: drop the finished jobs (cmake/DependenciesCore.cmake)
		bool freed_jobs = false;
		while (Job *job = Dequeue(true))
		{
			job->Release(); // (it has run: only the reference taken in Enqueue is left)
			freed_jobs = true;
		}
		if (freed_jobs)
			continue;
		if (!mThreads.empty())
			mSemaphore.Release((uint)mThreads.size());
]] _pool_fixed "${_pool_code}")
    string(REPLACE "JobSystemThreadPool::Dequeue()\n" "JobSystemThreadPool::Dequeue(bool inOnlyIfDone)\n" _pool_fixed "${_pool_fixed}")
    string(REPLACE [[
		if (head == mHead.load(std::memory_order_relaxed)) // Are head, tail and next consistent?
]] [[
		if (inOnlyIfDone && sGetIndex(next) != cNullIndex && !mJobs.Get(sGetIndex(next)).IsDone())
			return nullptr;
		if (head == mHead.load(std::memory_order_relaxed)) // Are head, tail and next consistent?
]] _pool_fixed "${_pool_fixed}")
    string(REPLACE "Dequeue();" "Dequeue(bool inOnlyIfDone = false);" _pool_header_fixed "${_pool_header}")
    if(NOT _pool_fixed MATCHES "Dequeue\\(true\\)" OR NOT _pool_fixed MATCHES "Dequeue\\(bool inOnlyIfDone\\)"
       OR NOT _pool_fixed MATCHES "if \\(inOnlyIfDone" OR _pool_header_fixed STREQUAL _pool_header)
        message(FATAL_ERROR "Jolt's JobSystemThreadPool changed: check whether it still needs the fix in cmake/DependenciesCore.cmake")
    endif()
    file(WRITE "${_pool}.h" "${_pool_header_fixed}")
    file(WRITE "${_pool}.cpp" "${_pool_fixed}")
endif()

# A soft body looks for the triangle of a terrain or mesh nearest to each of its particles, however far away it is: a flag 50 m
# above hilly ground went through thousands of triangles per particle, 20 ms a step. Only what the body can reach in the step
# matters (the bounds with which the broad phase looks for the shapes it may touch). (softbody_tests: far above a terrain)
set(_near "${jolt_SOURCE_DIR}/Jolt/Physics/Collision/CollideSoftBodyVert")
file(READ "${_near}exIterator.h" _near_iterator)
file(READ "${_near}icesVsTriangles.h" _near_triangles)
file(READ "${_soft}" _near_soft)
if(NOT _near_iterator MATCHES "Multi Engine: only what is near")  # (once, as above)
    string(REPLACE [[
	/// Update penetration of the current vertex
]] [[
	// Multi Engine: only what is near (cmake/DependenciesCore.cmake)
	float							mMaxDistance = FLT_MAX;

	/// Update penetration of the current vertex
]] _near_iterator_fixed "${_near_iterator}")
    string(REPLACE "mClosestDistanceSq = FLT_MAX;" "mMaxDistanceSq = inVertex.mMaxDistance < 1.0e18f? Square(inVertex.mMaxDistance) : FLT_MAX;\n\t\tmClosestDistanceSq = mMaxDistanceSq;"
           _near_triangles_fixed "${_near_triangles}")
    string(REPLACE "if (mClosestDistanceSq < FLT_MAX)" "if (mClosestDistanceSq < mMaxDistanceSq)" _near_triangles_fixed "${_near_triangles_fixed}")
    string(REPLACE "	float				mClosestDistanceSq;\n" "	float				mClosestDistanceSq;\n	float				mMaxDistanceSq;\n" _near_triangles_fixed "${_near_triangles_fixed}")
    string(REPLACE [[
	// Generate collision planes
	for (const CollidingShape &cs : mCollidingShapes)
		for (const LeafShape &shape : cs.mShapes)
			shape.mShape->CollideSoftBodyVertices(shape.mTransform, shape.mScale, CollideSoftBodyVertexIterator(mVertices.data() + inVertexStart), inNumVertices, int(&cs - mCollidingShapes.data()));
]] [[
	// Multi Engine: only what is near (cmake/DependenciesCore.cmake)
	AABox me_reach = mLocalBounds;
	me_reach.Encapsulate(mLocalPredictedBounds);
	CollideSoftBodyVertexIterator me_vertices(mVertices.data() + inVertexStart);
	me_vertices.mMaxDistance = me_reach.GetSize().Length() + mVertexRadius + CollideSoftBodyVerticesVsTriangles::sTriangleThickness;

	// Generate collision planes
	for (const CollidingShape &cs : mCollidingShapes)
		for (const LeafShape &shape : cs.mShapes)
			shape.mShape->CollideSoftBodyVertices(shape.mTransform, shape.mScale, me_vertices, inNumVertices, int(&cs - mCollidingShapes.data()));
]] _near_soft_fixed "${_near_soft}")
    string(REPLACE "#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>\n"
           "#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>\n#include <Jolt/Physics/Collision/Shape/ScaleHelpers.h>\n#include <Jolt/Physics/Collision/CollideSoftBodyVerticesVsTriangles.h>\n" _near_soft_fixed "${_near_soft_fixed}")
    if(_near_iterator_fixed STREQUAL _near_iterator OR NOT _near_triangles_fixed MATCHES "inVertex.mMaxDistance"
       OR NOT _near_triangles_fixed MATCHES "mClosestDistanceSq < mMaxDistanceSq" OR NOT _near_triangles_fixed MATCHES "float				mMaxDistanceSq"
       OR NOT _near_soft_fixed MATCHES "me_reach" OR NOT _near_soft_fixed MATCHES "CollideSoftBodyVerticesVsTriangles.h")
        message(FATAL_ERROR "Jolt's soft body collisions changed: check whether they still need the fix in cmake/DependenciesCore.cmake")
    endif()
    file(WRITE "${_near}exIterator.h" "${_near_iterator_fixed}")
    file(WRITE "${_near}icesVsTriangles.h" "${_near_triangles_fixed}")
    file(WRITE "${_soft}" "${_near_soft_fixed}")
endif()

# --- Recast & Detour: navigation meshes (package me.navigation; server, client and editor) -------
# zlib license. Recast builds the meshes (the editor's bake, tile rebuilds of dynamic obstacles),
# Detour holds them and answers queries (paths, nearest points, rays), DetourTileCache rebuilds tiles
# around obstacles. DetourCrowd is not used, except its free corridor functions (dtMergeCorridor*).
# Static and position independent: compiled into me.navigation only, never into the core.
FetchContent_Declare(recastnavigation
    URL https://github.com/recastnavigation/recastnavigation/archive/refs/tags/v1.6.0.tar.gz
    URL_HASH SHA256=d48ca0121962fa0639502c0f56c4e3ae72f98e55d88727225444f500775c0074
    SOURCE_SUBDIR __no_cmake__)
FetchContent_MakeAvailable(recastnavigation)
set(_rn ${recastnavigation_SOURCE_DIR})
# Detour keeps positions in float, whose steps are centimeters long hundreds of kilometers from the origin. The engine
# compiles copies of its sources in which every float is a double (Recast stays as it is: a tile is built around its own
# corner). The version numbers of the data are raised by 100, so data in floats is not taken for it
# (packages/me.navigation/src/NavTileFormat.cpp converts baked files that have it), and its parts are aligned to 8 bytes.
set(_dt ${CMAKE_BINARY_DIR}/detour_double)
foreach(_file
        Detour/Include/DetourAlloc.h Detour/Include/DetourAssert.h Detour/Include/DetourCommon.h Detour/Include/DetourMath.h
        Detour/Include/DetourNavMesh.h Detour/Include/DetourNavMeshBuilder.h Detour/Include/DetourNavMeshQuery.h
        Detour/Include/DetourNode.h Detour/Include/DetourStatus.h
        Detour/Source/DetourAlloc.cpp Detour/Source/DetourAssert.cpp Detour/Source/DetourCommon.cpp Detour/Source/DetourNavMesh.cpp
        Detour/Source/DetourNavMeshBuilder.cpp Detour/Source/DetourNavMeshQuery.cpp Detour/Source/DetourNode.cpp
        DetourTileCache/Include/DetourTileCache.h DetourTileCache/Include/DetourTileCacheBuilder.h
        DetourTileCache/Source/DetourTileCache.cpp DetourTileCache/Source/DetourTileCacheBuilder.cpp
        DetourCrowd/Include/DetourPathCorridor.h DetourCrowd/Source/DetourPathCorridor.cpp)
    file(READ ${_rn}/${_file} _code)
    string(REPLACE "<float.h>" "<cfloat>" _code "${_code}")
    string(REGEX REPLACE "([^A-Za-z0-9_])float([^A-Za-z0-9_])" "\\1double\\2" _code "${_code}")
    string(REGEX REPLACE "([^A-Za-z0-9_])(fabs|sqrt|floor|ceil|cos|sin|atan2)f\\(" "\\1\\2(" _code "${_code}")
    string(REGEX REPLACE "([^A-Za-z0-9_.])([0-9]+(\\.[0-9]*)?(e-?[0-9]+)?)f([^A-Za-z0-9_])" "\\1\\2\\5" _code "${_code}")
    string(REPLACE "FLT_MAX" "DBL_MAX" _code "${_code}")
    if(_file STREQUAL "Detour/Include/DetourCommon.h")
        string(REPLACE "return (x+3) & ~3;" "return (x+7) & ~7;" _changed "${_code}")
        string(REPLACE "inline void dtSwapEndian(double* v)
{
	unsigned char* x = (unsigned char*)v;
	dtSwapByte(x+0, x+3); dtSwapByte(x+1, x+2);" "inline void dtSwapEndian(double* v)
{
	unsigned char* x = (unsigned char*)v;
	dtSwapByte(x+0, x+7); dtSwapByte(x+1, x+6); dtSwapByte(x+2, x+5); dtSwapByte(x+3, x+4);" _changed "${_changed}")
        if(NOT _changed MATCHES "x\\+7\\) & ~7" OR NOT _changed MATCHES "x\\+3, x\\+4")
            message(FATAL_ERROR "DetourCommon.h changed: adapt the copy in doubles in cmake/DependenciesCore.cmake")
        endif()
        set(_code "${_changed}")
    endif()
    string(REPLACE "DT_NAVMESH_VERSION = 7;" "DT_NAVMESH_VERSION = 107;" _code "${_code}")
    string(REPLACE "DT_TILECACHE_VERSION = 1;" "DT_TILECACHE_VERSION = 101;" _code "${_code}")
    string(PREPEND _code "// Altered by Multi Engine (cmake/DependenciesCore.cmake): double instead of float. Not the original Detour.\n")
    file(CONFIGURE OUTPUT ${_dt}/${_file} CONTENT "@_code@" @ONLY)  # (written only when it changed)
endforeach()
foreach(_check "Detour/Include/DetourNavMesh.h|VERSION = 107" "DetourTileCache/Include/DetourTileCacheBuilder.h|VERSION = 101")
    string(REPLACE "|" ";" _check "${_check}")
    list(GET _check 0 _file)
    list(GET _check 1 _expected)
    file(READ ${_dt}/${_file} _code)
    if(NOT _code MATCHES "${_expected}")
        message(FATAL_ERROR "${_file} has another data version: raise it in cmake/DependenciesCore.cmake and look at NavTileFormat.cpp")
    endif()
endforeach()
add_library(me_recast STATIC
    ${_rn}/Recast/Source/Recast.cpp ${_rn}/Recast/Source/RecastAlloc.cpp ${_rn}/Recast/Source/RecastArea.cpp
    ${_rn}/Recast/Source/RecastAssert.cpp ${_rn}/Recast/Source/RecastContour.cpp ${_rn}/Recast/Source/RecastFilter.cpp
    ${_rn}/Recast/Source/RecastLayers.cpp ${_rn}/Recast/Source/RecastMesh.cpp ${_rn}/Recast/Source/RecastMeshDetail.cpp
    ${_rn}/Recast/Source/RecastRasterization.cpp ${_rn}/Recast/Source/RecastRegion.cpp
    ${_dt}/Detour/Source/DetourAlloc.cpp ${_dt}/Detour/Source/DetourAssert.cpp ${_dt}/Detour/Source/DetourCommon.cpp
    ${_dt}/Detour/Source/DetourNavMesh.cpp ${_dt}/Detour/Source/DetourNavMeshBuilder.cpp
    ${_dt}/Detour/Source/DetourNavMeshQuery.cpp ${_dt}/Detour/Source/DetourNode.cpp
    ${_dt}/DetourTileCache/Source/DetourTileCache.cpp ${_dt}/DetourTileCache/Source/DetourTileCacheBuilder.cpp
    ${_dt}/DetourCrowd/Source/DetourPathCorridor.cpp)
target_include_directories(me_recast SYSTEM PUBLIC ${_rn}/Recast/Include ${_dt}/Detour/Include ${_dt}/DetourTileCache/Include ${_dt}/DetourCrowd/Include)
# 64-bit polygon references (maps of 4 x 4 km have more tiles than 32-bit references allow) and a
# virtual query filter (per-instance filters: area masks, switched off polygons). Every user of the
# headers must see the same definitions: they are PUBLIC.
target_compile_definitions(me_recast PUBLIC DT_POLYREF64 DT_VIRTUAL_QUERYFILTER)
set_target_properties(me_recast PROPERTIES POSITION_INDEPENDENT_CODE ON)
