// Copyright (c) 2026 TXParticleDynamics. Licensed under the MIT License.

#pragma once
#include "infrastructure.hpp"
#include "debug.hpp"
#include "tx/impl/basic_storage.hpp"
#include "tx/impl/data_utils.hpp"
#include "tx/impl/geom_utils.hpp"
#include "tx/impl/geometry.hpp"
#include "tx/impl/numeric_utils.hpp"
#include "tx/basic_types.hpp"
#include "tx/type_traits.hpp"
#include <atomic>
#include <bit>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <array>

// ########################################
// $$$$$$$$$$$$$$$$ Engine $$$$$$$$$$$$$$$$
// ########################################
/**
 * WE LOVE VERLET
 */

namespace tx::ParticleDynamics {

// all configuration that are required to construct the engine
struct EngineParameters {
	u32 MaxEntityCount = 10000;
	u32 ThreadCount = 20;
	f32 ObjectRadius = 0.008f;
};
// all configuration that are not required to construct the engine
struct EngineConfig {
	bool BorderEnabled = false;
	f32 Friction = 0.999f;
	f32 CorrectionAlpha = 0.8f;
	f32 BorderRestitution = 1.0f;
};

class Engine {
public:
	Engine(EngineParameters param, EngineConfig config)
	    : m_param(param),
	      m_config(config), m_threads(param.ThreadCount),
	      m_distor(m_threads),
	      gs(param.MaxEntityCount, m_param.ObjectRadius,
		     m_threads, m_state.threadStatusCounter.get()) {
		stateInit_impl();
		memoryInit_impl();
	}

	Engine(const Engine& other) = delete;
	Engine& operator=(const Engine& other) = delete;
	Engine(Engine&& other) = delete;
	Engine& operator=(Engine&& other) = delete;

public:
	// ################ Main Loop Interface ################

	void update() { update_impl(); }

	template <std::invocable<std::span<const vec2>> Func>
	void draw(Func&& f) {
		f(std::span(m_data.pos.data, m_data.pos.data + m_state.objectCount));
	}

public:
	// ################ Public Interface ################

	EngineConfig& config() { return m_config; }

	u32 createObject(vec2 pos, vec2 initVel = tx::Origin) {
		if (m_state.objectCount >= m_param.MaxEntityCount) throw std::runtime_error(
			"Failed to create object: Maximum entity count reached.");
		m_data.pos[m_state.objectCount] = pos;
		m_data.vel[m_state.objectCount] = initVel;
		m_state.objectCount++;
		return m_state.objectCount - 1;
	}

	// ================ Physics Update ================

	void applyPointGravity(vec2 pos, f32 strength) {
		m_physicsInstructions.pointGravity.push_back({ pos, strength });
	}
	void applyUniformGravity(vec2 acc) {
		m_physicsInstructions.uniformGravity.acc += acc;
	}

	/**
	 * The extra public APIs are removed to achieve maximum performance on raw
	 * test. However the engine is setup for any additional features.
	 */

private:
	// ################ Runtime Data ################

	// determinded at construction
	EngineParameters m_param;

	struct Data_impl {
		tx::AlternatingBufferOverlay<vec2> posBuffer;
		tx::AlternatingBufferOverlay<vec2> velBuffer;
		tx::BasicSpan<vec2> pos;
		tx::BasicSpan<vec2> vel;
		// tx::BasicSpan<vec2> acc;
		// std::vector<vec2> acc;
		// std::vector<u32> ids; // ID of objects to adapt sorting
	} m_data;

	struct State_impl {
		u32 objectCount = 0;
		std::unique_ptr<std::atomic<u32>> threadStatusCounter =
		    std::make_unique<std::atomic<u32>>(0);

		u32 sideChunkGroupCount = 0;
		u32 chunkGroupSidelen = 0;

		// cached constants
		f32 ObjectDiameter;
		f32 ObjectDiameter2;

		struct {
			u32 xComponentUnit,
			    yComponentUnit;
			u32 bottomLeft,
			    bottomRight,
			    topLeft,
			    topRight;
			u32 topLeftRight;
		} chunk;
		u32 chunkSize;
	} m_state;

	EngineConfig m_config;

private:
	// ################ State Management ################

	void stateInit_impl() {
		// chunk group invariant: size must at lease be 2x2
		m_state.sideChunkGroupCount =
		    std::min(gs.masterSideCellCount() / 2,
			         u32{ 1 } << std::bit_width(tx::nextPowTwo(m_threads.size() * 8) - 1) / 2);
		m_state.chunkGroupSidelen = gs.masterSideCellCount() / m_state.sideChunkGroupCount;

		m_state.ObjectDiameter = m_param.ObjectRadius * 2;
		m_state.ObjectDiameter2 = tx::sq(m_param.ObjectRadius * 2);

		u32 unit = gs.chunkSideCellCount() - 1; // chunk max

		// clang-format off
		m_state.chunk.xComponentUnit = tx::ZGridToComponentX(unit);
		m_state.chunk.yComponentUnit = tx::ZGridToComponentY(unit);
		m_state.chunk.bottomLeft   = tx::ZGridToIndex({0   , 0   });
		m_state.chunk.bottomRight  = tx::ZGridToIndex({unit, 0   });
		m_state.chunk.topLeft      = tx::ZGridToIndex({0   , unit});
		m_state.chunk.topRight     = tx::ZGridToIndex({unit, unit});
		m_state.chunk.topLeftRight = tx::ZGridToIndex({1   , unit});
		// clang-format on
		m_state.chunkSize = sq(gs.chunkSideCellCount());
	}

private:
	// ################ Memory Management ################

	std::optional<StaticArena> m_arena; // contains all allocation of the engine

	// ---------------- Helpers ----------------

	template <class T, template <class...> class C>
	static void memoryAllocBasic_impl(StaticArenaGenerator& generator, u32 size, C<T>& c) {
		generator.allocate<T>(
		    size, StaticArenaConstructBasicContainer{ c });
	}
	template <class T, template <class...> class C>
	static void memoryAllocParam_impl(StaticArenaGenerator& generator, u32 size,
	                                  C<T>& c, typename C<T>::Parameters p = {}) {
		generator.allocate<T>(
		    size, StaticArenaConstructParameterizedContainer{ c, p });
	}

	// ---------------- Dispatch ----------------

	// aggregate memory initialization for the entire engine
	void memoryInit_impl() {
		m_arena.emplace(StaticArenaGenerator::generate(
		    [this](StaticArenaGenerator& generator) {
			    memoryInitBuffers_impl(generator);
			    gs.memoryInitBuffers(generator);
		    }));
		memoryInitBufferData_impl();

		m_physicsInstructions.pointGravity.reserve(4);
	}
	// local initialization for engin level buffers
	void memoryInitBuffers_impl(StaticArenaGenerator& generator) {
		memoryAllocParam_impl(generator, m_param.MaxEntityCount * 2, m_data.posBuffer, { 2 });
		memoryAllocParam_impl(generator, m_param.MaxEntityCount * 2, m_data.velBuffer, { 2 });
		//memoryAllocBasic_impl(generator, m_param.MaxEntityCount, m_data.acc);
	}
	// post claim init
	void memoryInitBufferData_impl() {
		m_data.pos = m_data.posBuffer.buffer();
		m_data.vel = m_data.velBuffer.buffer();
		gs.memoryInitBufferData();
	}

private:
	// ################ Collision Update Typedefs ################

	struct GridDirection {
		// clang-format off
		static constexpr u8 Interior = 0;
		static constexpr u8 Left     = 1 << 0;
		static constexpr u8 Bottom   = 1 << 1;
		static constexpr u8 Right    = 1 << 2;
		static constexpr u8 Top      = 1 << 3;
		// clang-format on
		static constexpr u8 All = Left | Bottom | Right | Top;
	};

private:
	// ################ Concurrency ################

	struct TaskGSMasterConstructSourceGridPos {
		struct Argument {
			const vec2* src;
			u32* dest;
			u32 size;
			u32 SideCellCount; // must be pow2
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			for (u32 i = 0; i < arg.size; i++) {
				uvec2 gridPos = findGridPos(*(arg.src + i), arg.SideCellCount);
				u32 xSentinel = findSentinel(gridPos.x, arg.SideCellCount);
				u32 ySentinel = findSentinel(gridPos.y, arg.SideCellCount);
				(*(arg.dest + i)) =
				    tx::ZGridToIndex(uvec2(
				        gridPos.x | xSentinel | ySentinel,
				        gridPos.y | xSentinel | ySentinel));
			}
		}
		static uvec2 findGridPos(vec2 pos, f32 SideCellCount) {
			return tx::toCoord<u32>((pos + vec2(1.0f)) * (0.5f * SideCellCount));
		}
		// check if v as a x/y coordinate is out of bound
		// produces 0b1111111111111111 when out of bound
		//         0b10000000000000000 otherwise
		static u32 findSentinel(u32 v, u32 SideCellCount) {
			return (u32{ 1 } << 16) - bool(v >> std::bit_width(SideCellCount - 1));
		}
		/**
		 * Handling out-of-range particles
		 * The grid system only spans the range of [-1, 1), and any particles
		 * with position outisde of that range are considered out-of-range.
		 * The policy chosen for out-of-range particles is simply ignore them.
		 * 
		 * To avoid branching, the above bit operation abomination was created.
		 * The invariant it produces is: When a particle is out-of-range, its
		 * grid system index is exactly 0xFFFFFFFF.
		 */
	};

	struct TaskGSMasterConstructSourceCompose {
		struct Argument {
			u32* destGridPos;
			u32* destObjectID;
			u32* src; // grid pos raw
			u32 srcSize;
			u32 idBase;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			u32 dest = 0;
			for (u32 i = 0; i < arg.srcSize; i++) {
				// arg.destGridPos[dest] = arg.src[i];
				// arg.destObjectID[dest] = i + arg.idBase;
				// dest += arg.src[i] != u32{ 0xFFFFFFFF };
				if (arg.src[i] != u32{ 0xFFFFFFFF }) {
					arg.destGridPos[dest] = arg.src[i];
					arg.destObjectID[dest] = i + arg.idBase;
					dest++;
				}
			}
		}
	};

	struct TaskGSMasterConstructSourceMeta {
		struct Argument {
			u32* src;
			u32 size;
			u32* dest;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			u32 acc = 0;
			for (u32 i = 0; i < arg.size; i++) {
				acc += *(arg.src + i) != 0xFFFFFFFFu;
			}
			*arg.dest = acc;
		}
	};

	struct TaskGSMasterConstructPrimarySortBucketIndex {
		struct Argument {
			u32 RadixDigit;
			u32 RadixBucketCount;
			u32 begin; // psa base
			u32* src; // gridPos
			u32 srcSize;
			u32* dest; // size = RadixBucketCount; BucketIndex
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			// collect count of each bucket (DevNote: optimization: unroll & SIMD)
			std::fill(arg.dest, arg.dest + arg.RadixBucketCount, 0);
			for (u32 i = 0; i < arg.srcSize; i++) {
				arg.dest[GridSystem_impl::radixLowerBits(arg.src[i], arg.RadixDigit)]++;
			}
			// construct psa (SIMDable)
			u32 acc = arg.begin;
			for (u32 i = 0; i < arg.RadixBucketCount; i++) {
				u32 old = acc;
				acc += arg.dest[i];
				arg.dest[i] = old;
			}
		}
	};

	struct TaskGSMasterConstructPrimarySortSort {
		struct Argument {
			u32 RadixDigit;
			u32* indexArray; // BucketIndex
			u32* src; // gridPos, size = size
			u32* dest; // Bucket, size = size
			u32* id; // ObjectID, size = size
			u32 size;
			u32* idSrc; // sourceObjectID
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			for (u32 i = 0; i < arg.size; i++) {
				u32 radix = GridSystem_impl::radixLowerBits(
				    arg.src[i], arg.RadixDigit);
				u32 index = arg.indexArray[radix]++;
				arg.dest[index] = GridSystem_impl::radixHigherBits(
				    arg.src[i], arg.RadixDigit);
				arg.id[index] = arg.idSrc[i];
			}
		}
	};

	struct TaskGSMasterConstructSecondarySortBucketElementCount {
		struct Argument {
			u32 RadixDigit;
			u32 RadixBucketCount;
			u32* index; // root of primarySortBucketIndex
			u32 indexStrideOffset;
			u32 indexStrideSize; // distribution
			u32 indexStrideCount; // thread count
			u32* src; // root of primary sort bucket
			u32* dest; // size = RadixBucketCount; BucketIndex
			u32* indexDest; // root of grid system indexArray
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			std::fill(arg.dest, arg.dest + arg.RadixBucketCount, 0);
			// counting
			// bucket is also the lower bits of the original grid index
			for (u32 bucket = arg.indexStrideOffset;
			     bucket < arg.indexStrideSize + arg.indexStrideOffset;
			     bucket++) {
				// for each stride
				for (u32 stride = 0; stride < arg.indexStrideCount; stride++) {

					// for every bucket in index
					u32 primaryIndex = bucket + stride * arg.RadixBucketCount;

					for (u32 j = arg.index[primaryIndex];
					     j < arg.index[primaryIndex + 1]; j++) {
						// for every element in the bucket

						arg.dest[arg.src[j]]++; // counting secondary bucket size
						// counting gridPos occurance
						// constructing grid system indexArray
						arg.indexDest[(arg.src[j] << arg.RadixDigit) | bucket]++;
					}
				}
			}
		}
	};

	struct TaskGSMasterConstructSecondarySortBucketIndexSum {
		struct Argument {
			u32 ThreadCount;
			u32 RadixBucketCount;
			u32* src; // first entry in first stride in BucketIndex
			u32 srcStrideSize;
			u32* res; // bucket index sum
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			for (u32 bucket = 0; bucket < arg.srcStrideSize; bucket++) {
				u32 acc = 0;
				for (u32 i = 0; i < arg.ThreadCount; i++) {
					acc += *(arg.src + bucket + i * arg.RadixBucketCount);
				}
				*(arg.res + bucket) = acc;
			}
		}
	};

	struct TaskGSMasterConstructSecondarySortBucketIndexPSA {
		struct Argument {
			u32 ThreadCount;
			u32 RadixBucketCount;
			u32* src; // first entry in first stride in BucketIndex
			u32 srcStrideSize;
			u32* sum; // bucket index sum
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			for (u32 bucket = 0; bucket < arg.srcStrideSize; bucket++) {
				u32 acc = arg.sum[bucket];
				for (u32 i = 0; i < arg.ThreadCount; i++) {
					u32 old = acc;
					acc += *(arg.src + bucket + i * arg.RadixBucketCount);
					*(arg.src + bucket + i * arg.RadixBucketCount) = old;
				}
			}
		}
	};

	struct TaskGSMasterConstructSecondarySortSort {
		struct Argument {
			u32 RadixBucketCount;
			u32* primaryIndex; // first stride in primarySortBucketIndex
			u32 primaryIndexStrideSize; // distribution
			u32 primaryIndexStrideCount; // thread count
			u32* src; // root of primary sort bucket
			u32* id; // root of primary object id
			u32* index; // BucketIndex
			u32* dest; // root of destination array
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			for (u32 bucket = 0; bucket < arg.primaryIndexStrideSize; bucket++) {
				for (u32 stride = 0; stride < arg.primaryIndexStrideCount; stride++) {
					u32 index = bucket + stride * arg.RadixBucketCount;
					for (u32 i = arg.primaryIndex[index]; i < arg.primaryIndex[index + 1]; i++)
						arg.dest[arg.index[arg.src[i]]++] = arg.id[i];
				}
			}
		}
	};

	struct TaskGSMasterConstructSecondarySortIndexArraySum {
		struct Argument {
			u32* src;
			u32 srcSize;
			u32* res;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			u32 sum = 0;
			for (u32 i = 0; i < arg.srcSize; i++) {
				sum += arg.src[i];
			}
			*arg.res = sum;
		}
	};

	struct TaskGSMasterConstructSecondarySortIndexArrayPSA {
		struct Argument {
			u32* src;
			u32 srcSize;
			u32 psaBase;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			u32 acc = arg.psaBase;
			for (u32 i = 0; i < arg.srcSize; i++) {
				u32 old = acc;
				acc += arg.src[i];
				arg.src[i] = old;
			}
		}
	};

	struct TaskGSChunkInitConstructCollectValidChunkCount {
		struct Argument {
			u32 SmallChunkThreshold;

			u32* src; // index array
			u32 size;
			u32* ret; // counter
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			u32 acc = 0;
			for (u32 i = 0; i < arg.size; i++) {
				u32 size = *(arg.src + i + 1) - *(arg.src + i);
				acc += size > arg.SmallChunkThreshold;
			}
			*arg.ret = acc;
		}
	};

	struct TaskGSChunkInitConstructCollectValidChunkConstruct {
		struct Argument {
			u32 SmallChunkThreshold;

			u32* src; // index array
			u32 size;
			u32 offset; // offset of src from index array root
			u32* dest;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			for (u32 i = 0; i < arg.size; i++)
				if (*(arg.src + i + 1) - *(arg.src + i) >
				    arg.SmallChunkThreshold)
					*arg.dest++ = arg.offset + i;
		}
	};

	struct TaskGSChunkInitConstructConstructMeta {
		struct Argument {
			u32* src; // valid chunk (filtered master index array)
			u32* indexSrc; // index array root from master
			u32 size;
			u32 begin; // offset of allocated range in chunk index array
			u32 chunkSize; // size of the index array of one chunk
			u32* dest; // offset array root
			u32* maxDest; // dest for the max value
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			u32 max = 0;
			for (u32 i = 0; i < arg.size; i++) {
				u32 curr = *(arg.src + i);
				max = std::max(*(arg.indexSrc + curr + 1) - *(arg.indexSrc + curr), max);
				*(arg.dest + curr) = arg.begin + i * arg.chunkSize;
			}
			*arg.maxDest = max;
		}
	};

	struct TaskGSChunkProcessorWorker {
		struct Argument {
			void operator()();

			void* chunkPtr; // chunk grid object
			u32 contextIndex;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			arg();
		}
	};

	template <class T>
	struct TaskGSApplyDestArray {
		struct Argument {
			u32* index; // gs dest array; source index of each
			T* src; // source root
			T* dest; // dest head
			u32 size;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			for (u32 i = 0; i < arg.size; i++)
				*arg.dest++ = *(arg.src + *arg.index++);
		}
	};

	template <u8 GCT>
	struct TaskCUProcessChunkGroup {
		struct Argument {
			void operator()();

			void* enginePtr;
			u32 index;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			arg();
		}
	};

	struct TaskPUWorker {
		struct Argument {
			void operator()();

			void* enginePtr;
			u32 begin, end;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			arg();
		}
	};

	struct TaskFence {
		struct Argument {
			std::atomic<u32>* counter;
		};
		template <class... Args>
		void operator()(std::variant<Args...>& varg) {
			Argument& arg = std::get<Argument>(varg);
			if (arg.counter->fetch_sub(1, std::memory_order_acq_rel) == 1)
				arg.counter->notify_one();
		}
	};

	using TaskList = tx::type_list_t<
	    TaskFence,

	    TaskGSMasterConstructSourceGridPos,
	    TaskGSMasterConstructSourceCompose,
	    TaskGSMasterConstructSourceMeta,
	    TaskGSMasterConstructPrimarySortBucketIndex,
	    TaskGSMasterConstructPrimarySortSort,
	    TaskGSMasterConstructSecondarySortBucketElementCount,
	    TaskGSMasterConstructSecondarySortBucketIndexSum,
	    TaskGSMasterConstructSecondarySortBucketIndexPSA,
	    TaskGSMasterConstructSecondarySortSort,
	    TaskGSMasterConstructSecondarySortIndexArraySum,
	    TaskGSMasterConstructSecondarySortIndexArrayPSA,

	    TaskGSChunkInitConstructCollectValidChunkCount,
	    TaskGSChunkInitConstructCollectValidChunkConstruct,
	    TaskGSChunkInitConstructConstructMeta,
	    TaskGSChunkProcessorWorker,

	    TaskGSApplyDestArray<vec2>,

	    TaskCUProcessChunkGroup<GridDirection::Interior>,
	    TaskCUProcessChunkGroup<GridDirection::Left>,
	    TaskCUProcessChunkGroup<GridDirection::Bottom>,
	    TaskCUProcessChunkGroup<GridDirection::Right>,
	    TaskCUProcessChunkGroup<GridDirection::Top>,
	    TaskCUProcessChunkGroup<GridDirection::Bottom | GridDirection::Left>,
	    TaskCUProcessChunkGroup<GridDirection::Bottom | GridDirection::Right>,
	    TaskCUProcessChunkGroup<GridDirection::Top | GridDirection::Left>,
	    TaskCUProcessChunkGroup<GridDirection::Top | GridDirection::Right>,

	    TaskPUWorker>;

	template <class T>
	using ThreadArgumentExtract_t = typename T::Argument;
	using ThreadArgument = tx::type_list_apply_t<
	    tx::type_list_transform_t<TaskList, ThreadArgumentExtract_t>,
	    std::variant>;

	using Thread = typename decltype(TaskList::apply(
	    []<class... Args>(tx::type_list_t<Args...>) {
		    return std::type_identity<TaskThread<ThreadArgument, Args...>>{};
	    }))::type;

	using Distributor = TaskThreadDistributor<ThreadArgument, Thread>;

	std::vector<Thread> m_threads;
	Distributor m_distor;

	// ================ Concurrency Helpers ================

	// assign with fences
	template <class... Func>
	static void threadAssign_impl(Distributor& distor,
	                              auto... args) {
		distor.assign<Func...>(args...);
	}

	// assign with fences
	template <class... Func>
	static void threadAssignFenced_impl(Distributor& distor,
	                                    std::atomic<u32>* counter,
	                                    auto... args) {
		distor.assign<Func..., TaskFence>(
		    args..., TaskFence::Argument{ counter });
	}

	template <class Func>
	static void threadRunFencedProcess_impl(std::atomic<u32>* counter,
	                                        u32 fenceCount, Func&& f) {
		counter->store(fenceCount, std::memory_order_release);
		f();
		u32 count = counter->load(std::memory_order_acquire);
		while (count != 0) {
			counter->wait(count, std::memory_order_acquire);
			count = counter->load(std::memory_order_acquire);
		}
	}

	// DevNote: Switch to std::latch for the entire fence system
	// Func: threaded directly to tx::distributePartitions
	template <class Func>
	static void threadDispatchProcess_impl(
	    u32 size, std::atomic<u32>* counter, u32 threadCount, Func&& f) {
		threadRunFencedProcess_impl(
		    counter, threadCount, [&f, size, threadCount] {
			    tx::distributePartitions(
			        size, threadCount, std::forward<Func>(f));
		    });
	}
	template <class Func>
	static void threadDispatchProcessAligned_impl(
	    u32 size, std::atomic<u32>* counter, u32 threadCount, u32 alignment, Func&& f) {
		threadRunFencedProcess_impl(
		    counter, threadCount, [&f, size, threadCount, alignment] {
			    tx::distributePartitionsAligned(
			        size, threadCount, alignment, std::forward<Func>(f));
		    });
	}

	// ================ Local Helpers ================

	template <class Func>
	void dispatchProcess_impl(u32 size, Func&& f) {
		threadDispatchProcess_impl(
		    size, m_state.threadStatusCounter.get(),
		    m_threads.size(), std::forward<Func>(f));
	}
	template <class Func>
	void dispatchProcessAligned_impl(u32 size, u32 align, Func&& f) {
		threadDispatchProcessAligned_impl(
		    size, m_state.threadStatusCounter.get(),
		    m_threads.size(), align, std::forward<Func>(f));
	}

private:
	// ################ Top Level Update ################

	void update_impl() {
		updatePhysics_impl();
		updateGS_impl();
		updateCollision_impl();

		for (u32 i = 1; i < gs.master.indexArray.size - 1; i++) {
			debugger.push(gs.master.indexArray[i + 1] - gs.master.indexArray[i], i);
		}
		debugger.conclude();
	}

private:
	// ################ Physics Update ################
	// Physics effects (excluding collision as it's core logic, not effect)

	// ================ Dispatch ================

	struct PointGravity {
		vec2 pos;
		f32 strength;
	};
	struct UniformGravity {
		vec2 acc;
	};
	struct {
		// using std::vector here because instruction are not expected to exist
		// in large quantity and have dynamic size.
		std::vector<PointGravity> pointGravity;
		UniformGravity uniformGravity;
	} m_physicsInstructions;

	// apply all physics effects and step integration
	void updatePhysics_impl() {
		// dispatch workers
		dispatchProcess_impl(
		    m_state.objectCount, [this](u32 begin, u32 end) {
			    threadAssignFenced_impl<TaskPUWorker>(
			        m_distor, m_state.threadStatusCounter.get(),
			        TaskPUWorker::Argument{ this, begin, end });
		    });

		m_physicsInstructions.pointGravity.clear();
		m_physicsInstructions.uniformGravity = {};
	}

	void updatePhysicsWorker_impl(u32 begin, u32 end) {
		// cached context
		vec2* __restrict dataPos = m_data.pos.data;
		vec2* __restrict dataVel = m_data.vel.data;
		const f32 friction = m_config.Friction;
		const vec2 uniformGravity = m_physicsInstructions.uniformGravity.acc;
		const PointGravity* __restrict pointGravityArr = m_physicsInstructions.pointGravity.data();
		const u32 pointGravitySize = m_physicsInstructions.pointGravity.size();
		const bool BorderEnabled = m_config.BorderEnabled;
		const f32 worldBorder = 1.0f - m_param.ObjectRadius - tx::epsilon;
		const f32 borderRestitution = m_config.BorderRestitution;

		if (pointGravitySize == 1) {
			const PointGravity pointGravityPoint = *pointGravityArr;

			for (u32 i = begin; i < end; i++) {
				// local cache
				vec2 acc = {};
				vec2 pos = dataPos[i];
				vec2 vel = dataVel[i];

				updatePhysicsPointGravityPoint_impl(pos, vel, acc, pointGravityPoint);
				updatePhysicsUniformGravity_impl(pos, vel, acc, uniformGravity);
				updatePhysicsIntegrate_impl(pos, vel, acc, friction);

				if (BorderEnabled) {
					vel.x = std::abs(pos.x) > worldBorder ? -vel.x * borderRestitution : vel.x;
					vel.y = std::abs(pos.y) > worldBorder ? -vel.y * borderRestitution : vel.y;
					pos.x = std::clamp(pos.x, -worldBorder, worldBorder);
					pos.y = std::clamp(pos.y, -worldBorder, worldBorder);
				}

				dataPos[i] = pos;
				dataVel[i] = vel;
			}
			return;
		}

		for (u32 i = begin; i < end; i++) {
			// local cache
			vec2 acc = {};
			vec2 pos = dataPos[i];
			vec2 vel = dataVel[i];

			updatePhysicsPointGravity_impl(pos, vel, acc, pointGravityArr, pointGravitySize);
			updatePhysicsUniformGravity_impl(pos, vel, acc, uniformGravity);
			updatePhysicsIntegrate_impl(pos, vel, acc, friction);

			if (BorderEnabled) {
				vel.x = std::abs(pos.x) > worldBorder ? -vel.x * borderRestitution : vel.x;
				vel.y = std::abs(pos.y) > worldBorder ? -vel.y * borderRestitution : vel.y;
				pos.x = std::clamp(pos.x, -worldBorder, worldBorder);
				pos.y = std::clamp(pos.y, -worldBorder, worldBorder);
			}

			dataPos[i] = pos;
			dataVel[i] = vel;
		}
	}

	// ================ Physics ================

	void updatePhysicsPointGravity_impl(
	    vec2& pos, vec2& vel, vec2& acc, const PointGravity* __restrict arr, u32 count) {
		for (u32 i = 0; i < count; i++)
			updatePhysicsPointGravityPoint_impl(pos, vel, acc, arr[i]);
	}
	void updatePhysicsPointGravityPoint_impl(
	    vec2& pos, vec2&, vec2& acc, const PointGravity& point) {
		vec2 nuv = tx::normalize(point.pos - pos);
		acc += point.strength * nuv;
	}
	void updatePhysicsUniformGravity_impl(vec2&, vec2&, vec2& acc, vec2 gravityAcc) {
		acc += gravityAcc;
	}

	void updatePhysicsIntegrate_impl(vec2& pos, vec2& vel, vec2 acc, f32 friction) {
		vel = vel * friction + acc;
		pos += vel;
	}

private:
	// ################ Grid System ################

	class GridSystem_impl {
		friend TaskGSChunkProcessorWorker::Argument;
		friend Engine;

	public:
		// ================ Task Utility ================

		static u32 radixLowerBits(u32 val, u32 RadixDigit) {
			return val & ((u32{ 1 } << RadixDigit) - 1);
		}
		static u32 radixHigherBits(u32 val, u32 RadixDigit) {
			return val >> RadixDigit;
		}

	public:
		// ================ Lifetime ================

		GridSystem_impl(u32 MaxEntityCount, f32 ObjectRadius,
		                std::span<Thread> threads,
		                std::atomic<u32>* counter)
		    : m_context(
		          [&]() {
			          u32 aggregateSideCellCount =
			              tx::lastPowTwo(static_cast<u32>(std::ceil(1.0 / ObjectRadius)));
			          u32 exponent = std::bit_width(aggregateSideCellCount) - 1;
			          u32 masterExp = findMasterExponent_impl(exponent);
			          //std::cout << exponent << ' ' << masterExp << '\n';
			          return Context_impl(
			              threads, Distributor(threads), counter,
			              aggregateSideCellCount,
			              u32{ 1 } << masterExp,
			              u32{ 1 } << (exponent - masterExp),
			              MaxEntityCount);
		          }()),
		      master(&m_context),
		      chunk(&master, &m_context) {}

		u32 findMasterExponent_impl(u32 exponent) {
			// The range of the grid is deliberately hard bounded, because
			// anything higher then 2^16 is utterly impossible in this
			// architecture, bounded by hardware bandwidth.
			// clang-format off
			switch (exponent) {
			case 1:  return 1u;  break;
			case 2:  return 2u;  break;
			case 3:  return 3u;  break;
			case 4:  return 4u;  break;
			case 5:  return 5u;  break;
			case 6:  return 6u;  break;
			case 7:  return 7u;  break;
			case 8:  return 8u;  break; // gn == 256;   min radius = 0.001953126
			case 9:  return 9u;  break; // gn == 512;   min radius = 0.000976563
			case 10: return 7u;  break; // gn == 1024;  min radius = 0.000488282
			case 11: return 8u;  break; // gn == 2048;  min radius = 0.000244141
			case 12: return 8u;  break; // gn == 4096;  min radius = 0.000122071
			case 13: return 9u;  break; // gn == 8192;  min radius = 0.000061036
			case 14: return 9u;  break; // gn == 16384; min radius = 0.000030518
			case 15: return 10u; break; // gn == 32768; min radius = 0.000015259
			case 16: return 10u; break; // gn == 65536; min radius = 0.000007630
			// clang-format on
			default:
				throw std::runtime_error(
				    std::format("Grid side cell count exceed upper limit. "
					            "Hint: Object radius too small. "
					            "SideCellCount = {}",
					            u32{ 1 } << exponent));
			}
		}

	public:
		// ================ Public Accessor ================

		u32 objectCount() { return master.destArray.count; }

		u32 aggregateSideCellCount() const { return m_context.AggregateSideCellCount; }
		u32 masterSideCellCount() const { return m_context.MasterSideCellCount; }
		u32 chunkSideCellCount() const { return m_context.ChunkSideCellCount; }

	public:
		// ================ Public Interface ================

		void update(std::span<const vec2> posBuffer) {
			master.update(posBuffer);
			chunk.update();
		}

		void memoryInitBuffers(StaticArenaGenerator& generator) {
			master.memoryInitBuffers(generator);
			chunk.memoryInitBuffers(generator);
		}
		void memoryInitBufferData() {
			master.memoryInitBufferData();
			chunk.memoryInitBufferData();
			chunk.assignBuffer(
			    master.memoryProvideReusableBuffer(),
			    master.memoryProvideReusableBufferSize());
		}

	private:
		// ================ Data Types ================

		// dynamic buffer that consist a element count member
		template <class T>
		struct DBuffer : public tx::BasicSpan<T> {
			using BasicSpan<T>::BasicSpan;
			u32 count = 0;
		};
		template <class T>
		using SBuffer = tx::BasicSpan<T>;
		// constant buffer containing value init once at startup
		template <class T>
		using CBuffer = tx::BasicSpan<T>;

	private:
		// ================ Meta Data ================

		struct Context_impl {
			std::span<Thread> threads;
			Distributor distor;
			std::atomic<u32>* threadStatusCounter = nullptr;

			u32 AggregateSideCellCount = 0;
			u32 MasterSideCellCount = 0;
			u32 ChunkSideCellCount = 0;

			u32 MaxEntityCount = 0;
		} m_context;

	private:
		// ================ Master Grid ================

		class MasterGrid_impl {
		public:
			MasterGrid_impl(Context_impl* context)
			    : m_context(context) { initState_impl(); }

		public:
			void update(std::span<const vec2> posBuffer) {
				m_source.pos = posBuffer;
				construct_impl();
			}

			void memoryInitBuffers(StaticArenaGenerator& generator) {
				initBuffers_impl(generator);
			}
			void memoryInitBufferData() { initBufferData_impl(); }

			u8* memoryProvideReusableBuffer() {
				return reinterpret_cast<u8*>(m_data.sourceGridPosRaw.data);
			}
			u32 memoryProvideReusableBufferSize() {
				// hardcoded to the internal memory layout
				return (m_context->MaxEntityCount * 5 +
				        m_state.RadixBucketCount * (1 + m_context->threads.size() * 2) + 2) *
				       sizeof(u32);
			}

		public:
			// ================ Interface Data ================

			// master index array
			// mapping index range in position array of each chunk
			SBuffer<u32> indexArray;
			// destination array, aligned to new position array sorted in grid
			// order, mapped by master index array, storing source index from
			// previous position array
			DBuffer<u32> destArray;

		public:
			// ================ Meta Data ================

			Context_impl* m_context = nullptr;

			struct Source_impl {
				std::span<const vec2> pos;
			} m_source;

			struct State_impl {
				u32 RadixDigit = 0;
				u32 RadixBucketCount = 0;
			} m_state;

		private:
			// ================ Runtime Data ================

			struct Data_impl {
				// when reading names in here, add an imaginary "Array" suffix

				SBuffer<u32> sourcePSABase; // inclusive psa
				DBuffer<u32> sourceGridPosRaw;
				DBuffer<u32> sourceGridPos;
				DBuffer<u32> sourceObjectID;
				SBuffer<u32> primarySortBucket; // {Buckets}[ThreadCount]
				SBuffer<u32> primarySortObjectID; // parallel to primarySortBucket
				// [RadixBucketCount][ThreadCount]
				SBuffer<u32> primarySortBucketIndex; // store global index in bucket
				SBuffer<u32> secondarySortBucketIndex;
				SBuffer<u32> secondarySortBucketIndexSum;
				CBuffer<u32> secondarySortDistribution; // per thread in bucket index
				SBuffer<u32> secondarySortIndexArraySum;

				/**
			     * primarySortBucket and primarySortObjectID have dynamic size, but
			     * because they are always accessed via index array, their size
			     * does not matter, therefore are SBuffer but not DBuffer.
			     */
			} m_data;

			void initState_impl() {
				m_state.RadixBucketCount = m_context->MasterSideCellCount;
				//std::cout << 2.0f / m_context->MasterSideCellCount;
				m_state.RadixDigit = std::bit_width(m_context->MasterSideCellCount - 1);
			}

			void initBuffers_impl(
			    StaticArenaGenerator& gen) {
				// clang-format off
				u32 n  = m_context->MaxEntityCount;
				u32 gn = m_context->MasterSideCellCount;
				u32 t  = m_context->threads.size();
				u32 bn = m_state.RadixBucketCount;
				memoryAllocBasic_impl(gen, sq(gn) + 1, indexArray);
				memoryAllocBasic_impl(gen, n,          destArray);
				memoryAllocBasic_impl(gen, t + 1,      m_data.sourcePSABase);
				memoryAllocBasic_impl(gen, n,          m_data.sourceGridPosRaw);
				memoryAllocBasic_impl(gen, n,          m_data.sourceGridPos);
				memoryAllocBasic_impl(gen, n,          m_data.sourceObjectID);
				memoryAllocBasic_impl(gen, n,          m_data.primarySortBucket);
				memoryAllocBasic_impl(gen, n,          m_data.primarySortObjectID);
				memoryAllocBasic_impl(gen, bn * t + 2, m_data.primarySortBucketIndex);
				memoryAllocBasic_impl(gen, bn * t,     m_data.secondarySortBucketIndex);
				memoryAllocBasic_impl(gen, bn,         m_data.secondarySortBucketIndexSum);
				memoryAllocBasic_impl(gen, t,          m_data.secondarySortDistribution);
				memoryAllocBasic_impl(gen, t,          m_data.secondarySortIndexArraySum);
				// clang-format on
			}

			// called after buffers are claimed
			void initBufferData_impl() {
				m_data.sourcePSABase.data[0] = 0;
				m_data.primarySortBucketIndex.data[0] = 0;
				tx::distributePartitionsAligned(
				    m_state.RadixBucketCount, m_context->threads.size(),
				    tx::CacheLineCapacity<u32>,
				    [this](u32 begin, u32 end, u32 tIndex) {
					    m_data.secondarySortDistribution.data[tIndex] = end - begin;
				    });
			}

		private:
			// ================ Local Helpers ================

			template <class Func>
			void dispatchProcess_impl(u32 size, Func&& f) {
				threadDispatchProcess_impl(
				    size, m_context->threadStatusCounter,
				    m_context->threads.size(), std::forward<Func>(f));
			}
			template <class Func>
			void dispatchProcessAligned_impl(u32 size, u32 align, Func&& f) {
				threadDispatchProcessAligned_impl(
				    size, m_context->threadStatusCounter,
				    m_context->threads.size(), align, std::forward<Func>(f));
			}

		private:
			// ================ Construction Logic Implementation ================

			void construct_impl() {
				// init construction state
				m_context->distor.reset();
				m_data.primarySortBucketIndex.data[0] = 0;

				constructSource_impl();
				constructPrimarySort_impl();
				constructSecondarySort_impl();
			}

			void constructSource_impl() {
				constructSourceGridPosRaw_impl();
				constructSourceMeta_impl();
				constructSourceCompose_impl();
			}
			void constructSourceGridPosRaw_impl() {
				m_data.sourceGridPosRaw.count = m_source.pos.size();
				dispatchProcess_impl(
				    m_source.pos.size(), [this](u32 begin, u32 end) {
					    threadAssignFenced_impl<TaskGSMasterConstructSourceGridPos>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSMasterConstructSourceGridPos::Argument{
					            m_source.pos.data() + begin,
					            m_data.sourceGridPosRaw.data + begin, end - begin,
					            m_context->MasterSideCellCount });
				    });
			}
			void constructSourceMeta_impl() {
				dispatchProcess_impl(
				    m_data.sourceGridPosRaw.count, [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<TaskGSMasterConstructSourceMeta>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSMasterConstructSourceMeta::Argument{
					            m_data.sourceGridPosRaw.data + begin, end - begin,
					            m_data.sourcePSABase.data + tIndex });
				    });
				u32 acc = 0;
				for (u32 i = 0; i < m_data.sourcePSABase.size; i++) {
					u32 old = acc;
					acc += m_data.sourcePSABase[i];
					m_data.sourcePSABase[i] = old;
				}

				m_data.sourceGridPos.count =
				    m_data.sourcePSABase.data[m_data.sourcePSABase.size - 1];
				m_data.sourceObjectID.count = m_data.sourceGridPos.count;
				destArray.count = m_data.sourceGridPos.count;
			}
			void constructSourceCompose_impl() {
				dispatchProcess_impl(
				    m_data.sourceGridPosRaw.count, [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<TaskGSMasterConstructSourceCompose>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSMasterConstructSourceCompose::Argument{
					            m_data.sourceGridPos.data + m_data.sourcePSABase.data[tIndex],
					            m_data.sourceObjectID.data + m_data.sourcePSABase.data[tIndex],
					            m_data.sourceGridPosRaw.data + begin,
					            end - begin, begin });
				    });
			}

			void constructPrimarySort_impl() {
				constructPrimarySortBucketIndex_impl();
				constructParimarySortSort_impl();
			}
			// counting
			void constructPrimarySortBucketIndex_impl() {
				dispatchProcess_impl(
				    m_data.sourceGridPos.count, [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<TaskGSMasterConstructPrimarySortBucketIndex>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSMasterConstructPrimarySortBucketIndex::Argument{
					            m_state.RadixDigit, m_state.RadixBucketCount,
					            begin, m_data.sourceGridPos.data + begin, end - begin,
					            m_data.primarySortBucketIndex.data + 1 +
					                tIndex * m_state.RadixBucketCount });
				    });

				// random patch from Gemini
				// m_data.primarySortBucketIndex
				//     .data[m_context->threads.size() *
				// 	          m_state.RadixBucketCount +
				// 	      1] = m_data.sourceGridPos.count;
			}
			// sorting
			void constructParimarySortSort_impl() {
				dispatchProcess_impl(
				    m_data.sourceGridPos.count, [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<TaskGSMasterConstructPrimarySortSort>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSMasterConstructPrimarySortSort::Argument{
					            m_state.RadixDigit,
					            m_data.primarySortBucketIndex.data + 1 +
					                tIndex * m_state.RadixBucketCount,
					            m_data.sourceGridPos.data + begin,
					            m_data.primarySortBucket.data,
					            m_data.primarySortObjectID.data,
					            end - begin, m_data.sourceObjectID.data + begin });
				    });
			}

			/**
			 * The transformation of m_data.primarySortBucketIndex array
			 * Upon close inspection, a consistent pattern appears during primary
			 * sort: all references to primary sort bucket index duuring primary
			 * sort has an offset of 1. which means there's an untouched slot at
			 * the very start of the bucket index array with constant value of 0.
			 * After primary sort, all indices in primary bucket index array
			 * becomes end, which means the entire thing effectively shifted left
			 * by one slot. and now in secondary sort, all references to primary
			 * sort are without the 1 slot offset, which means now that one slot
			 * at the front became the one slot erased by previously shifting it
			 * to left by one slot. and the value of that slot is always 0, since
			 * it's an exclusive psa. therefore during the secondary sort, the
			 * primary bucket index is still a perfect exlusive psa.
			 */

			void constructSecondarySort_impl() {
				constructSecondarySortBucketElementCount_impl();
				constructSecondarySortBucketIndex_impl();
				constructSecondarySortSort_impl();
				constructSecondarySortIndexArray_impl();
			}
			/**
			 * Counts the element of each thread partition.
			 * After this process, m_data.secondarySortBucketIndex contains the
			 * element count of each thread in each bucket. Note that the buckets
			 * now are secondary bucket, aka high bits.
			 * 
			 * Also constructs grid system indexArray.
			 * False sharing when writing into indexArray is avoided by deliberate
			 * design: Each thread handles a certain count of complete buckets from primary
			 * sort, which are also the lower bits of the grid index. Which means,
			 * every thread writes to contiguous strides in indexArray. And by
			 * partitioning the buckets such that every thread process bucket count
			 * that are multiples of a cache line size, false sharing is completely
			 * avoided.
			 */
			void constructSecondarySortBucketElementCount_impl() {
				std::fill(indexArray.begin(), indexArray.end(), 0);
				threadRunFencedProcess_impl(
				    m_context->threadStatusCounter, m_context->threads.size(),
				    [this] {
					    u32 begin = 0;
					    for (u32 i = 0; i < m_data.secondarySortDistribution.size; i++) {
						    threadAssignFenced_impl<TaskGSMasterConstructSecondarySortBucketElementCount>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSMasterConstructSecondarySortBucketElementCount::Argument{
						            m_state.RadixDigit, m_state.RadixBucketCount,
						            m_data.primarySortBucketIndex.data, begin,
						            m_data.secondarySortDistribution.data[i],
						            m_data.secondarySortDistribution.size,
						            m_data.primarySortBucket.data,
						            m_data.secondarySortBucketIndex.data +
						                i * m_state.RadixBucketCount,
						            indexArray.data });
						    begin += m_data.secondarySortDistribution.data[i];
					    }
				    });
			}
			/**
		 * Using the element count data from
		 * constructSecondarySortBucketElementCount_impl, this process compose
		 * the actual bucket index array by building a stride psa
		 */
			void constructSecondarySortBucketIndex_impl() {
				threadRunFencedProcess_impl(
				    m_context->threadStatusCounter, m_context->threads.size(),
				    [this] {
					    u32 begin = 0;
					    for (u32 i = 0; i < m_data.secondarySortDistribution.size; i++) {
						    threadAssignFenced_impl<TaskGSMasterConstructSecondarySortBucketIndexSum>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSMasterConstructSecondarySortBucketIndexSum::Argument{
						            static_cast<u32>(m_context->threads.size()),
						            m_state.RadixBucketCount,
						            m_data.secondarySortBucketIndex.data + begin,
						            m_data.secondarySortDistribution.data[i],
						            m_data.secondarySortBucketIndexSum.data + begin });
						    begin += m_data.secondarySortDistribution.data[i];
					    }
				    });
				u32 acc = 0;
				for (u32 i = 0; i < m_state.RadixBucketCount; i++) {
					u32 old = acc;
					acc += m_data.secondarySortBucketIndexSum.data[i];
					m_data.secondarySortBucketIndexSum.data[i] = old;
				}
				threadRunFencedProcess_impl(
				    m_context->threadStatusCounter, m_context->threads.size(),
				    [this] {
					    u32 begin = 0;
					    for (u32 i = 0; i < m_data.secondarySortDistribution.size; i++) {
						    threadAssignFenced_impl<TaskGSMasterConstructSecondarySortBucketIndexPSA>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSMasterConstructSecondarySortBucketIndexPSA::Argument{
						            static_cast<u32>(m_context->threads.size()),
						            m_state.RadixBucketCount,
						            m_data.secondarySortBucketIndex.data + begin,
						            m_data.secondarySortDistribution.data[i],
						            m_data.secondarySortBucketIndexSum.data + begin });
						    begin += m_data.secondarySortDistribution.data[i];
					    }
				    });
			}
			void constructSecondarySortSort_impl() {
				threadRunFencedProcess_impl(
				    m_context->threadStatusCounter, m_context->threads.size(),
				    [this] {
					    u32 begin = 0;
					    for (u32 i = 0; i < m_data.secondarySortDistribution.size; i++) {
						    threadAssignFenced_impl<TaskGSMasterConstructSecondarySortSort>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSMasterConstructSecondarySortSort::Argument{
						            m_state.RadixBucketCount,
						            m_data.primarySortBucketIndex.data + begin,
						            m_data.secondarySortDistribution.data[i],
						            static_cast<u32>(m_data.secondarySortDistribution.size),
						            m_data.primarySortBucket.data,
						            m_data.primarySortObjectID.data,
						            m_data.secondarySortBucketIndex.data +
						                i * m_state.RadixBucketCount,
						            destArray.data });
						    begin += m_data.secondarySortDistribution.data[i];
					    }
				    });
			}
			// construct psa of index array
			void constructSecondarySortIndexArray_impl() {
				dispatchProcessAligned_impl(
				    indexArray.size, tx::CacheLineCapacity<u32>,
				    [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<
					        TaskGSMasterConstructSecondarySortIndexArraySum>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSMasterConstructSecondarySortIndexArraySum::Argument{
					            indexArray.data + begin, end - begin,
					            m_data.secondarySortIndexArraySum.data + tIndex });
				    });
				u32 acc = 0;
				for (u32 i = 0; i < m_data.secondarySortIndexArraySum.size; i++) {
					u32 old = acc;
					acc += m_data.secondarySortIndexArraySum.data[i];
					m_data.secondarySortIndexArraySum.data[i] = old;
				}
				dispatchProcessAligned_impl(
				    indexArray.size, tx::CacheLineCapacity<u32>,
				    [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<
					        TaskGSMasterConstructSecondarySortIndexArrayPSA>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSMasterConstructSecondarySortIndexArrayPSA::Argument{
					            indexArray.data + begin, end - begin,
					            *(m_data.secondarySortIndexArraySum.data + tIndex) });
				    });
				indexArray.back() = m_data.sourceGridPos.count;
			}
		} master;

	private:
		// ================ Chunk Grid ================

		// manager of all chunks
		class ChunkGrid_impl {
			/**
			 * The 2 tasks of chunk construction are:
			 * - Construct the index array of chunks
			 * - Update destArray in master for each respective chunk's grid
			 */

			/**
			 * --- Chunk Processing ---
			 * In the process of chunk construction, all chunks are evenly
			 * distributed across all threads. Each thread process each chunk
			 * sequencially. Each thread owns and operates on it's own context,
			 * including all intermediate buffer and variables.
			 * In the system described above, a thread is called a processor.
			 */

			/**
			 * --- Memory Management ---
			 * All memory usage for intermediate buffer during chunk processing,
			 * which excludes result buffers, are reusing the intermediate
			 * buffers from MasterGrid Construction.
			 * As mentioned above, each processor owns it's own context. Each
			 * context is individually cache line aligned, and each processor
			 * strictly operates within it's own context.
			 */

			/**
			 * --- Empty/Small Chunk Optimization (ESCO) ---
			 * When a chunk contains no object or objects less then a threshold
			 * where the memory footprint of an entire chunk index array is a
			 * bigger price to pay then brute forcing the chunk, the chunk is
			 * ignored in chunk construction. Such chunk is called a flat chunk.
			 * For any flat chunk, it's corresponding entry in offsetArray is
			 * tx::InvalidU32, and it will occupy no space in indexArray.
			 * During collision detection, a flat chunk is treated as one grid
			 * cell where every object it contains is checked in brute force.
			 */
		public:
			friend TaskGSChunkProcessorWorker::Argument;

		public:
			ChunkGrid_impl(MasterGrid_impl* master, Context_impl* context)
			    : m_context(context), m_source(master) { initState_impl(); }


		public:
			// ================ Public Interface ================

			void update() { construct_impl(); }

			void memoryInitBuffers(StaticArenaGenerator& generator) {
				initBuffers_impl(generator);
			}
			void memoryInitBufferData() {
				initBufferData_impl();
			}

			void assignBuffer(u8* buffer, u32 size) {
				initAssign_impl(buffer, size);
			}

		public:
			// ================ Interface Data ================

			// mapping the offset of each chunk in chunk index array
			// aligned with master's index array
			tx::BasicSpan<u32> offsetArray;
			// the array of all index arrays of all chunks (arena)
			// all indices are relative to their respective chunk root,
			// which is found in master's index array.
			tx::BasicSpan<u16> indexArray;

		private:
			// ================ Constants ================

			// estimated maximum object count in one grid cell when no overlap
			// is present
			static constexpr u32 CellMaxObjectCount = 8;
			// the object threshold to determine if a chunk is considered as
			// small chunk when attempting to apply ESCO
			static constexpr u32 SmallChunkThreshold = 8;

		private:
			// ================ Meta Data ================

			Context_impl* m_context = nullptr;

			struct Source_impl {
				MasterGrid_impl* master = nullptr;
				u32 chunkCount = 0, chunkSize = 0, threadCount = 0;
			} m_source;

			struct State_impl {
				// arena construction state
				u8* arenaPtr;
				u32 arenaSize;
			} m_state;

		private:
			// ================ Intermediate Data ================

			struct Data_impl {
				SBuffer<u32> validPSA; // exclusive begin psa
				DBuffer<u32> validChunk;
				// the maximum object count in one chunk of each processor
				SBuffer<u32> processorMaxObject;
			} m_data;

		private:
			// ================ Chunk Construction Data ================

			// per-processor context
			struct alignas(tx::CacheLineSize) ProcessorContext_impl {
				struct Data_impl {
					// persistent members
					template <class T>
					using SpillBuffer = tx::SpillBufferOverlay<
					    T, tx::DynamicArenaOverlay::Allocator<T>>;

					std::optional<SpillBuffer<u32>> resultDestBuffer;
					std::optional<SpillBuffer<u16>> sourceGridIndexBuffer;

					// result buffers

					// memory in indexArray, update every chunk
					tx::BasicSpan<u16> resultIndex;
					tx::BasicSpan<u32> resultDest; // local stashing hologram

					// intermediate buffers

					tx::BasicSpan<u16> sourceGridIndex; // cached grid index
				} data;

				struct State_impl {
					/**
					 * state is updated after processing every chunk
					 */
					u16* indexBufferHead = nullptr;
					u32* chunkSrc = nullptr;
					u32 chunkCount = 0;
				} state;
			};
			SBuffer<ProcessorContext_impl> m_processorContextArray;

		private:
			// ================ Helpers ================

			// ---------------- Concurrency ----------------

			template <class Func>
			void dispatchProcess_impl(u32 size, Func&& f) {
				threadDispatchProcess_impl(
				    size, m_context->threadStatusCounter,
				    m_context->threads.size(), std::forward<Func>(f));
			}
			template <class Func>
			void dispatchProcessAligned_impl(u32 size, u32 align, Func&& f) {
				threadDispatchProcessAligned_impl(
				    size, m_context->threadStatusCounter,
				    m_context->threads.size(), align, std::forward<Func>(f));
			}

			template <class Func>
			void runFencedProcess_impl(Func&& f) {
				threadRunFencedProcess_impl(
				    m_context->threadStatusCounter, m_context->threads.size(),
				    std::forward<Func>(f));
			}


			// ---------------- Chunk Interpreter ----------------

			u32 chunkBegin(u32 chunkIndex) { return m_source.master->indexArray[chunkIndex]; }
			u32 chunkEnd(u32 chunkIndex) { return m_source.master->indexArray[chunkIndex + 1]; }
			// object count
			u32 chunkSize(u32 chunkIndex) { return chunkEnd(chunkIndex) - chunkBegin(chunkIndex); }

		private:
			// ================ Initialization ================
			/**
			 * Initialization is the context construction before actual sorting
			 * logic. Some are executed once at init time and some are executed
			 * every construct.
			 * All initialization are initializing buffers.
			 */

			// ---------------- Init ----------------

			// global, on init
			void initState_impl() {
				m_source.chunkCount = sq(m_context->MasterSideCellCount);
				m_source.chunkSize = sq(m_context->ChunkSideCellCount);
				m_source.threadCount = m_context->threads.size(); // thread n
			}
			void initBuffers_impl(StaticArenaGenerator& gen) {
				u32 maxPossibleActiveChunkCount = std::min(
				    m_source.chunkCount, m_context->MaxEntityCount);
				memoryAllocBasic_impl(gen, m_source.chunkCount, offsetArray);
				memoryAllocBasic_impl(gen, maxPossibleActiveChunkCount * m_source.chunkSize, indexArray);
				memoryAllocBasic_impl(gen, m_source.threadCount, m_processorContextArray);
			}
			void initBufferData_impl() {
				std::fill(offsetArray.begin(), offsetArray.end(), tx::InvalidU32);
			}

			// ---------------- Buffer Assignment ----------------

			// global, per buffer assignment
			void initAssign_impl(u8* buffer, u32 size) {
				// all sizes are in unit of byte

				// ---------------- Overflow Guard ----------------
				// calculating the aggregate footprint of chunk grid
				// hardcoded to the internal memory layout

				u32 maxPossibleActiveChunkCount = std::min(
				    m_source.chunkCount, m_context->MaxEntityCount);
				u32 intermediateFootprint =
				    (m_source.threadCount * 2 + maxPossibleActiveChunkCount) * sizeof(u32);

				u32 chunkObjectCount =
				    CellMaxObjectCount * sq(m_context->ChunkSideCellCount);
				// calculating the footprint of one processor context
				// must be updated if adding a buffer to the processor context
				u32 contextSize = chunkObjectCount * sizeof(u32) +
				                  chunkObjectCount * sizeof(u16);
				u32 contextFootprint = tx::nextAlign(contextSize, tx::CacheLineSize);
				u32 contextAggregateFootprint = contextFootprint * m_source.threadCount;

				u32 aggregateFootprint = intermediateFootprint + contextAggregateFootprint + tx::CacheLineSize;
				if (aggregateFootprint > size) throw std::runtime_error(
					"Aggregate footprint of ChunkGrid overflows reusable memory of MasterGrid.");

				// ---------------- Intermediate Buffers ----------------
				// for init construct

				m_data.processorMaxObject = tx::consumeBuffer<u32>(buffer, size, m_source.threadCount);
				m_data.validPSA = tx::consumeBuffer<u32>(buffer, size, m_source.threadCount);
				m_data.validChunk = tx::consumeBuffer<u32>(buffer, size, maxPossibleActiveChunkCount);

				// ---------------- Processor Context ----------------


				// align buffer to cache line
				u8* bufferAligned = tx::nextAlign(buffer, tx::CacheLineSize);
				size -= static_cast<u32>(bufferAligned - buffer);
				buffer = bufferAligned;

				m_state.arenaPtr = buffer + contextAggregateFootprint;
				m_state.arenaSize = size - contextAggregateFootprint;

				DynamicArenaOverlay arena = initArenaConstruct_impl();
				for (u32 i = 0; i < m_source.threadCount; i++) {
					initAssignProcessor_impl(
					    m_processorContextArray[i],
					    impl::consumeBuffer(buffer, contextFootprint), arena);
				}
			}
			// per processor, per buffer assignment
			void initAssignProcessor_impl(
			    ProcessorContext_impl& context, u8* buffer, DynamicArenaOverlay arena) {
				u32 chunkObjectCount = CellMaxObjectCount * sq(m_context->ChunkSideCellCount);

				context.data.resultDestBuffer.emplace(
				    impl::consumeBuffer<u32>(buffer, chunkObjectCount),
				    chunkObjectCount, arena.allocator<u32>());
				context.data.sourceGridIndexBuffer.emplace(
				    impl::consumeBuffer<u16>(buffer, chunkObjectCount),
				    chunkObjectCount, arena.allocator<u16>());

				// skiping resultIndex since it is dynamically allocated every
				// construct
				// skiping spill buffer mapped since they are dynamically
				// assigned by spill buffer's request
			}

			// ---------------- Arena Construction ----------------
			// per update as the memory of the arena is being overwritten every
			// update

			DynamicArenaOverlay initArenaConstruct_impl() {
				return DynamicArenaOverlay(
				    m_state.arenaPtr, m_state.arenaSize);
			}

			// ---------------- Construct ----------------

			// global, per construct
			void initConstruct_impl() {
				initArenaConstruct_impl();
				initConstructCollectValidChunk_impl();
				initConstructConstructMeta_impl();
				initConstructProcessors_impl();
			}

			void initConstructCollectValidChunk_impl() {
				// first pass: counting
				dispatchProcess_impl(
				    m_source.chunkCount, [this](u32 begin, u32 end, u32 i) {
					    threadAssignFenced_impl<TaskGSChunkInitConstructCollectValidChunkCount>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSChunkInitConstructCollectValidChunkCount::Argument{
					            SmallChunkThreshold,
					            m_source.master->indexArray.data + begin,
					            end - begin, m_data.validPSA.data + i });
				    });
				// psa
				u32 acc = 0;
				for (u32 i = 0; i < m_data.validPSA.size; i++) {
					u32 old = acc;
					acc += m_data.validPSA.data[i];
					m_data.validPSA.data[i] = old;
				}
				m_data.validChunk.count = acc;
				// second pass: constructing
				dispatchProcess_impl(
				    m_source.chunkCount, [this](u32 begin, u32 end, u32 i) {
					    threadAssignFenced_impl<TaskGSChunkInitConstructCollectValidChunkConstruct>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSChunkInitConstructCollectValidChunkConstruct::Argument{
					            SmallChunkThreshold,
					            m_source.master->indexArray.data + begin,
					            end - begin, begin,
					            m_data.validChunk.data + m_data.validPSA.data[i] });
				    });
			}

			void initConstructConstructMeta_impl() {
				// construct offset array and collect meta data:
				// - processorMaxObject
				// distributed in processor distribution
				std::fill(offsetArray.begin(), offsetArray.end(), tx::InvalidU32);
				dispatchProcess_impl(
				    m_data.validChunk.count, [this](u32 begin, u32 end, u32 i) {
					    threadAssignFenced_impl<TaskGSChunkInitConstructConstructMeta>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSChunkInitConstructConstructMeta::Argument{
					            m_data.validChunk.data + begin, m_source.master->indexArray.data,
					            end - begin, begin * m_source.chunkSize, m_source.chunkSize,
					            offsetArray.data, m_data.processorMaxObject.data + i });
					    ProcessorContext_impl& context = m_processorContextArray[i];
					    context.state.chunkSrc = m_data.validChunk.data + begin;
					    context.state.chunkCount = end - begin;
				    });
			}

			void initConstructProcessors_impl() {
				u32 acc = 0;
				for (u32 i = 0; i < m_source.threadCount; i++)
					initConstructProcessor_impl(i, acc);
			}
			void initConstructProcessor_impl(u32 contextIndex, u32& indexBufferHead) {
				ProcessorContext_impl& context = m_processorContextArray[contextIndex];
				u32 maxObject = m_data.processorMaxObject.data[contextIndex]; // max object count
				context.data.resultIndex.data = indexArray.data + indexBufferHead;
				context.data.resultIndex.size = m_source.chunkSize;
				context.data.resultDest = context.data.resultDestBuffer->request(maxObject);
				context.data.sourceGridIndex = context.data.sourceGridIndexBuffer->request(maxObject);
				indexBufferHead += context.state.chunkCount * m_source.chunkSize;
			}

		private:
			// ================ Aggregate Construction ================

			void construct_impl() {
				initConstruct_impl();
				constructChunkProcess_impl();
				uninitProcessorContext_impl();
			}

			void uninitProcessorContext_impl() {
				for (ProcessorContext_impl& c : m_processorContextArray) {
					c.data.resultDestBuffer->clearCache();
					c.data.sourceGridIndexBuffer->clearCache();
				}
			}

		private:
			// ================ Chunk Processing ================
			// the processor worker function to dispatch chunk construction

			void constructChunkProcess_impl() {
				runFencedProcess_impl([this] {
					for (u32 i = 0; i < m_source.threadCount; i++)
						threadAssignFenced_impl<TaskGSChunkProcessorWorker>(
						    m_context->distor, m_context->threadStatusCounter,
						    TaskGSChunkProcessorWorker::Argument{ this, i });
				});
			}

			// ---------------- Processor Worker Dispatch ----------------

			// this function will be called by TaskGSChunkProcessorWorker
			// it is the root function of a processor
			void constructChunkProcessProcessorWorker_impl(u32 contextIndex) {
				ProcessorContext_impl& context = m_processorContextArray[contextIndex];
				for (u32 i = 0; i < context.state.chunkCount; i++) {
					constructChunk_impl(context);
					context.state.chunkSrc++;
					context.data.resultIndex.data += m_source.chunkSize;
				}
			}

		private:
			// ================ Chunk Construction ================
			// construction logic of a single chunk
			// chunk information is extracted from ProcessorContext::State_impl

			/// @param id the index of the chunk in master index array
			void constructChunk_impl(ProcessorContext_impl& context) {
				std::fill(context.data.resultIndex.data,
				          context.data.resultIndex.data + context.data.resultIndex.size, 0);
				constructChunkPrimaryIteration_impl(context);
				constructChunkBuildPSA_impl(context);
				constructChunkSecondaryIteration_impl(context);
				std::copy(context.data.resultDest.data,
				          context.data.resultDest.data + chunkSize(*context.state.chunkSrc),
				          m_source.master->destArray.data +
				              chunkBegin(*context.state.chunkSrc));
			}
			/**
			 * The first iteration over the objects in the chunk.
			 * This iteration computes the grid index of each object,
			 * and accumulate cell object count in index array.
			 */
			void constructChunkPrimaryIteration_impl(ProcessorContext_impl& context) {
				u32 chunkIndex = *context.state.chunkSrc;
				u32 begin = chunkBegin(chunkIndex);
				u32 size = chunkSize(chunkIndex);

				f32 chunkSideLen = 2.0f / m_context->MasterSideCellCount;

				// center of the chunk
				vec2 chunkPos = tx::worldToNDC(vec2(tx::ZGridToPos(chunkIndex)),
				                               m_context->MasterSideCellCount) +
				                vec2(chunkSideLen * 0.5f);

				for (u32 i = 0; i < size; i++) {
					u32 posIndex = m_source.master->destArray[begin + i];
					// pos relative to chunk center, ranging in [-1.0f, 1.0f]
					vec2 pos = (m_source.master->m_source.pos[posIndex] - chunkPos) /
					           (chunkSideLen * 0.5f);
					u16 gridIndex = tx::ZGridToIndex(tx::min(
					    uvec2(tx::NDCtoWorld(pos, m_context->ChunkSideCellCount)),
					    uvec2(m_context->ChunkSideCellCount - 1)));
					context.data.sourceGridIndex.data[i] = gridIndex;
					context.data.resultIndex.data[gridIndex]++;
				}
			}
			/**
			 * An exclusive begin psa is built here. During second iteration
			 * each entry will be incremented exactly to their end, shifting
			 * to an exclusive end psa, which is the desired result index
			 * array.
			 */
			void constructChunkBuildPSA_impl(ProcessorContext_impl& context) {
				u32 acc = 0;
				for (u32 i = 0; i < context.data.resultIndex.size; i++) {
					u32 old = acc;
					acc += context.data.resultIndex.data[i];
					context.data.resultIndex.data[i] = old;
				}
			}
			/**
			 * The second iteration over the objects in the chunk.
			 * This iteration distributes destination array, increment the
			 * index array to it's final form.
			 */
			void constructChunkSecondaryIteration_impl(ProcessorContext_impl& context) {
				u32 chunkIndex = *context.state.chunkSrc;
				u32 begin = chunkBegin(chunkIndex);
				u32 size = chunkSize(chunkIndex);
				for (u32 i = 0; i < size; i++) {
					u32 gridIndex = context.data.sourceGridIndex.data[i];
					u32 destIndex = context.data.resultIndex.data[gridIndex]++;
					context.data.resultDest.data[destIndex] = m_source.master->destArray[begin + i];
				}
			}
		} chunk;
	} gs;

private:
	// ################ Grid System Integration ################

	void updateGS_impl() {
		gs.update(std::span(m_data.pos.data, m_state.objectCount));
		m_state.objectCount = gs.objectCount();
		updateGSApplyDestArray_impl();
	}

	void updateGSApplyDestArray_impl() {
		updateGSApplyDestArrayBuffer_impl(m_data.posBuffer);
		updateGSApplyDestArrayBuffer_impl(m_data.velBuffer);
		m_data.pos = m_data.posBuffer.swap();
		m_data.vel = m_data.velBuffer.swap();
	}
	template <class T>
	void updateGSApplyDestArrayBuffer_impl(
	    tx::AlternatingBufferOverlay<T>& buffer) {
		dispatchProcess_impl(
		    m_state.objectCount, [this, &buffer](u32 begin, u32 end) {
			    threadAssignFenced_impl<TaskGSApplyDestArray<T>>(
			        m_distor, m_state.threadStatusCounter.get(),
			        typename TaskGSApplyDestArray<T>::Argument{
			            gs.master.destArray.data + begin,
			            buffer.buffer(0).data(),
			            buffer.buffer(1).data() + begin, end - begin });
		    });
	}

private:
	// ################ Grid System Debugging ################

	// void checkGSValid_impl() {
	// 	updateGS_impl();
	// 	tx::PackedPartedView view = m_gs.view(m_data.pos.data());
	// 	for (u32 i = 0; i < view.size_partition(); i++) {
	// 		std::span s = view[i];
	// 		for (u32 j = 0; j < s.size(); j++) {
	// 			u32 actual = tx::ZGridToIndex(TaskGSConstructSourceGridPos::findGridPos(
	// 			    s[j], m_param.GridSideCellCount));
	// 			if (i != actual) {
	// 				//std::cerr << "[Error]: GS check failed!" << std::endl;
	// 				debugger.terminate();
	// 				debugger.push(
	// 				    { s[j], i, actual, (u32)s.size() });
	// 			}
	// 		}
	// 	}
	// 	//debugger.save("/home/TX_Jerry/Programming/dev/TXParticleDynamics/build/bin/debug.txt");
	// 	//debugger.terminate();
	// }

private:
	// ################ Collision Update ################

	// ================ Top Level Dispatch ================
	/**
	 * --- Chunk Group ---
	 * Each thread process a square group of chunks, which is consecutive in
	 * morton order, and have side length strictly of power of 2.
	 * 
	 * --- Color Group ---
	 * There are 4 Chunk Groups in one Color Group. Thoughout the aggregate
	 * collision update update process, 4 passes though the color groups are
	 * performed. Each pass, formally known as Color Pass, distribute one chunk
	 * group from each color group to all threads.
	 */

	void updateCollision_impl() {
		u32 xComponent = tx::ZGridToComponentX(m_state.chunkGroupSidelen);
		u32 yComponent = tx::ZGridToComponentY(m_state.chunkGroupSidelen);

		threadRunFencedProcess_impl(
		    m_state.threadStatusCounter.get(), m_threads.size(), [this]() {
			    updateCollisionColorPass_impl<
			        GridDirection::Bottom | GridDirection::Left>(0);
		    });
		threadRunFencedProcess_impl(
		    m_state.threadStatusCounter.get(), m_threads.size(), [this, xComponent]() {
			    updateCollisionColorPass_impl<
			        GridDirection::Bottom | GridDirection::Right>(xComponent);
		    });
		threadRunFencedProcess_impl(
		    m_state.threadStatusCounter.get(), m_threads.size(), [this, yComponent]() {
			    updateCollisionColorPass_impl<
			        GridDirection::Top | GridDirection::Left>(yComponent);
		    });
		threadRunFencedProcess_impl(
		    m_state.threadStatusCounter.get(), m_threads.size(), [this, xComponent, yComponent]() {
			    updateCollisionColorPass_impl<
			        GridDirection::Top | GridDirection::Right>(
			        xComponent | yComponent);
		    });
	}
	// Color passes are offseted by chunk group side length
	/// @param offset offset of the first chunk group in first color group
	template <u8 GCT>
	void updateCollisionColorPass_impl(u32 offset) {
		// *I know the component -> index -> component round trip is
		// exceptionally stupid, but I refuse to give up the encapsulation.*
		u32 xComponentBase = tx::ZGridIndexComponentX(offset);
		u32 yComponent = tx::ZGridIndexComponentY(offset);

		const u32 n = m_state.sideChunkGroupCount / 2; // color group count
		// color group sidelen
		const u32 cn = m_state.chunkGroupSidelen * 2;

		auto incrementX = [cn](u32& component) {
			component = tx::ZGridIndexComponentAddX(component, cn);
		};
		auto incrementY = [cn, &yComponent]() {
			yComponent = tx::ZGridIndexComponentAddY(yComponent, cn);
		};

		{ // bottom row
			u32 xComponent = xComponentBase;

			updateCollisionPushTask_impl<
			    (GCT & (GridDirection::Bottom | GridDirection::Left))>(
			    xComponent | yComponent);
			incrementX(xComponent);
			for (u32 j = 1; j < n - 1; j++) {
				updateCollisionPushTask_impl<(GCT & GridDirection::Bottom)>(
				    xComponent | yComponent);
				incrementX(xComponent);
			}
			updateCollisionPushTask_impl<
			    (GCT & (GridDirection::Bottom | GridDirection::Right))>(
			    xComponent | yComponent);

			incrementY();
		}
		// main rows
		for (u32 i = 1; i < n - 1; i++) {
			u32 xComponent = xComponentBase;

			// left
			updateCollisionPushTask_impl<
			    (GCT & GridDirection::Left)>(
			    xComponent | yComponent);
			incrementX(xComponent);
			for (u32 j = 1; j < n - 1; j++) {
				updateCollisionPushTask_impl<
				    GridDirection::Interior>(
				    xComponent | yComponent);
				incrementX(xComponent);
			}
			// right
			updateCollisionPushTask_impl<
			    (GCT & GridDirection::Right)>(
			    xComponent | yComponent);

			incrementY();
		}
		{ // top row
			u32 xComponent = xComponentBase;

			// left
			updateCollisionPushTask_impl<
			    (GCT & (GridDirection::Top | GridDirection::Left))>(
			    xComponent | yComponent);
			incrementX(xComponent);
			for (u32 j = 1; j < n - 1; j++) {
				updateCollisionPushTask_impl<
				    (GCT & GridDirection::Top)>(
				    xComponent | yComponent);
				incrementX(xComponent);
			}
			// right
			updateCollisionPushTask_impl<
			    (GCT & (GridDirection::Top | GridDirection::Right))>(
			    xComponent | yComponent);
		}

		// insert fence
		for (u32 i = 0; i < m_threads.size(); i++) {
			threadAssignFenced_impl<>(m_distor, m_state.threadStatusCounter.get());
		}
	}
	// push a single chunk group
	template <u8 GCT>
	void updateCollisionPushTask_impl(u32 index) {
		threadAssign_impl<TaskCUProcessChunkGroup<GCT>>(
		    m_distor, typename TaskCUProcessChunkGroup<GCT>::Argument{
		                  this, index });
	}

	// ================ Chunk Group Processing ================
	/**
	 * --- Recursive Descent ---
	 * The goal of recursive descent is to maximize the region iterated with
	 * ZGrid order of the edge chunk groups.
	 * Since ZGrid order does not have a clean presentation of edges that
	 * row-major has, the general multi-iteration approach is flawed here.
	 * Recursive Descent solve the problem by taking advantage of the recursive
	 * nature of ZGrid, dividing the chunk group into 4 quadrants every level
	 * of recursion, and emit the chunk update at primitive chunk group size.
	 * Each quadrant inherits the property of their parent. For example, the
	 * bottomLeft quadrant of a bottomLeft chunk group is still bottomLeft; But
	 * it's topRight quadrant becomes interior.
	 */

	/// @param index in gs.master.indexArray of the bottomLeft chunk of the
	///              chunk group
	template <u8 GCT>
	void updateCollisionChunkGroup_impl(u32 index) {
		updateCollisionChunkGroupQuadrant_impl<GCT>(
		    Quadrant(index, m_state.chunkGroupSidelen));
	}

	// ---------------- Utility ----------------

	struct Quadrant {
		u32 index; // ZGrid index
		u32 sidelen;
	};

	// assuming q is not primitive
	// quadrants are ordered in ZGrid order, not classic quadrant order
	std::array<Quadrant, 4> updateCollisionChunkGroupFindQuadrants_impl(Quadrant q) {
		u32 half = q.sidelen / 2;
		u32 xComponent = tx::ZGridIndexComponentX(q.index);
		u32 yComponent = tx::ZGridIndexComponentY(q.index);
		u32 xComponentAdv = tx::ZGridIndexComponentAddX(q.index, half); // mid-point
		u32 yComponentAdv = tx::ZGridIndexComponentAddY(q.index, half); // mid-point
		return { Quadrant{ q.index, half },
		         Quadrant{ xComponentAdv | yComponent, half },
		         Quadrant{ xComponent | yComponentAdv, half },
		         Quadrant{ xComponentAdv | yComponentAdv, half } };
	}

	// ---------------- Recursive Descent ----------------

	// recursion node
	template <u8 GCT>
	void updateCollisionChunkGroupQuadrant_impl(Quadrant q) {
		if constexpr (GCT == GridDirection::Interior) {
			updateCollisionChunkGroupInterior_impl(q);
			return;
		}

		// primitive check
		if (q.sidelen == 2) {
			updateCollisionChunkGroupPrimitive_impl<GCT>(q);
			return;
		}

		// recursive descent
		auto [bl, br, tl, tr] = updateCollisionChunkGroupFindQuadrants_impl(q);
		// clang-format off
		updateCollisionChunkGroupQuadrant_impl<GCT & (GridDirection::Bottom | GridDirection::Left )>(bl);
		updateCollisionChunkGroupQuadrant_impl<GCT & (GridDirection::Bottom | GridDirection::Right)>(br);
		updateCollisionChunkGroupQuadrant_impl<GCT & (GridDirection::Top    | GridDirection::Left )>(tl);
		updateCollisionChunkGroupQuadrant_impl<GCT & (GridDirection::Top    | GridDirection::Right)>(tr);
		// clang-format on
		if constexpr (false) {
			// anyone who looked at this must honor the absolute majestic beauty of it
			// clang-format off
			if        constexpr (GCT == (GridDirection::Bottom | GridDirection::Left )) {
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Bottom | GridDirection::Left >(bl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Bottom                       >(br);
				updateCollisionChunkGroupQuadrant_impl<                        GridDirection::Left >(tl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(tr);
			} else if constexpr (GCT == (GridDirection::Bottom | GridDirection::Right)) {
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Bottom                       >(bl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Bottom | GridDirection::Right>(br);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(tl);
				updateCollisionChunkGroupQuadrant_impl<                        GridDirection::Right>(tr);
			} else if constexpr (GCT == (GridDirection::Top    | GridDirection::Left )) {
				updateCollisionChunkGroupQuadrant_impl<                        GridDirection::Left >(bl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(br);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Top    | GridDirection::Left >(tl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Top                          >(tr);
			} else if constexpr (GCT == (GridDirection::Top    | GridDirection::Right)) {
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(bl);
				updateCollisionChunkGroupQuadrant_impl<                        GridDirection::Right>(br);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Top                          >(tl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Top    | GridDirection::Right>(tr);
			} else if constexpr (GCT == GridDirection::Left  ) {
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Left                         >(bl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(br);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Left                         >(tl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(tr);
			} else if constexpr (GCT == GridDirection::Bottom) {
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Bottom                       >(bl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Bottom                       >(br);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(tl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(tr);
			} else if constexpr (GCT == GridDirection::Right ) {
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(bl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Right                        >(br);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(tl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Right                        >(tr);
			} else if constexpr (GCT == GridDirection::Top   ) {
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(bl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Interior                     >(br);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Top                          >(tl);
				updateCollisionChunkGroupQuadrant_impl<GridDirection::Top                          >(tr);
			}
			// clang-format on
		}
	}

	// ---------------- Primitive Update ----------------
	// dispatching the smallest sub quadrant of a chunk group
	// The primitive is a 2x2 chunk group quadrant

	void updateCollisionChunkGroupInterior_impl(Quadrant q) {
		// ZGrid order iteration
		// *This is what all of recursive descent is optimizing for.*
		u32 end = q.index + sq(q.sidelen);
		for (u32 i = q.index; i < end; i++) {
			updateCollisionChunk_impl<GridDirection::All>(i);
		}
	}

	// assuming q is not interior
	template <u8 GCT>
	void updateCollisionChunkGroupPrimitive_impl(Quadrant q) {
		// clang-format off
		updateCollisionChunk_impl<static_cast<u8>(~(GCT & (GridDirection::Bottom | GridDirection::Left )))>(q.index);
		updateCollisionChunk_impl<static_cast<u8>(~(GCT & (GridDirection::Bottom | GridDirection::Right)))>(q.index + 1);
		updateCollisionChunk_impl<static_cast<u8>(~(GCT & (GridDirection::Top    | GridDirection::Left )))>(q.index + 2);
		updateCollisionChunk_impl<static_cast<u8>(~(GCT & (GridDirection::Top    | GridDirection::Right)))>(q.index + 3);
		// clang-format on
	}

	// ================ Chunk Update ================
	/**
	 * The neighbor mask here defines "What sides can a cell touch?"
	 */

	/// @param index in gs.chunk.offsetArray of the chunk
	///              This index is the morton code in master.indexArray
	template <u8 Neighbors>
	void updateCollisionChunk_impl(u32 index) {
		u32 chunkOffset = gs.chunk.offsetArray[index];
		if (chunkOffset == tx::InvalidU32 || gs.chunkSideCellCount() == 1)
			updateCollisionChunkESC_impl<Neighbors>(index);
		else
			updateCollisionChunkStandard_impl(
			    index, chunkOffset,
			    updateCollisionChunkStandardFetchNeighbor_impl<Neighbors>(index));
	}

	// ---------------- Utility ----------------

	struct Cell {
		// a range directly in position array
		u32 begin, end;
	};
	static Cell chunkCell(u16* chunk, u32 chunkBase, u32 index) {
		return Cell{ chunkBase + (index ? chunk[index - 1] : 0),
		             chunkBase + chunk[index] };
	}

	// ---------------- Standard Chunk ----------------
	// non-esc chunk

	// ---------------- Gather Inter-Chunk Information ----------------
	/**
	 * data structure: each array stores the neighors each respective edge
	 * needs to process.
	 * 
	 * The size of each array is determinded relative to the theoretical
	 * maximum of chunk side length C, constrained by hardware memory
	 * limitation.
	 * C = 2 ^ (16 - 10) = 64
	 */
	struct EdgeNeighbors {
		static constexpr u32 C = 64;
		// inter-chunk neighbors of edge cells
		std::array<Cell, 3> bottom[C - 1] = {}; // 3 inter-chunk neighbors
		std::array<Cell, 2> left[C - 1] = {}; // 2 inter-chunk neighbors
		std::array<Cell, 1> right[C - 1] = {}; // 1 inter-chunk neighbors
		std::array<Cell, 4> bottomLeft = {};
	};

	// fetch the cell array of the inter-chunk neighbors of edge cells
	template <u8 Neighbors>
	auto updateCollisionChunkStandardFetchNeighbor_impl(u32 index) {
		EdgeNeighbors data;

		/**
		 * Note the special cases:
		 * - bottomLeft only have one cell - the bottoLeft cell
		 * - the last element of bottom is special: one of it's neighbor is in
		 *   bottomRight chunk, not bottom
		 */

		u32 xComponent = tx::ZGridIndexComponentX(index);
		u32 yComponent = tx::ZGridIndexComponentY(index);
		u32 yComponentBottom = tx::ZGridIndexComponentSubY(index, 1u);
		u32 xComponentLeft = tx::ZGridIndexComponentSubX(index, 1u);
		u32 xComponentRight = tx::ZGridIndexComponentAddX(index, 1u);

		u32 bottomIndex = xComponent | yComponentBottom;
		u32 leftIndex = xComponentLeft | yComponent;
		u32 rightIndex = xComponentRight | yComponent;
		u32 bottomLeftIndex = xComponentLeft | yComponentBottom;
		u32 bottomRightIndex = xComponentRight | yComponentBottom;

		auto visitChunk =
		    [this](u32 index,
			       std::invocable<u16*, u32> auto&& chunkcb,
			       std::invocable<Cell> auto&& esccb) {
			    u32 offset = gs.chunk.offsetArray[index];
			    if (offset == tx::InvalidU32) {
				    esccb(Cell{ gs.master.indexArray[index],
					            gs.master.indexArray[index + 1] });
			    } else {
				    chunkcb(gs.chunk.indexArray.data + offset,
					        gs.master.indexArray[index]);
			    }
		    };

		u32 chunkSidelen = gs.chunkSideCellCount();

		if constexpr ((Neighbors & GridDirection::Bottom) &&
		              (Neighbors & GridDirection::Left))
			visitChunk(
			    bottomLeftIndex,
			    [&](u16* chunk, u32 base) {
				    data.bottomLeft[0] = chunkCell(chunk, base, m_state.chunk.topRight);
			    },
			    [&](Cell chunk) {
				    data.bottomLeft[0] = chunk;
			    });

		if constexpr (Neighbors & GridDirection::Bottom)
			visitChunk(
			    bottomIndex,
			    [&](u16* chunk, u32 base) {
				    data.bottomLeft[1] = chunkCell(chunk, base, m_state.chunk.topLeft);
				    data.bottomLeft[2] = chunkCell(chunk, base, m_state.chunk.topLeftRight);

				    const u32 n = chunkSidelen - 1;
				    u32 yComponent = m_state.chunk.yComponentUnit;
				    u32 xComponent = tx::ZGridToComponentX(2u);
				    // pre loop manual assignment for the range the loop cannot cover
				    // first 2 cells
				    {
					    Cell a = chunkCell(chunk, base, m_state.chunk.topLeft);
					    Cell b = chunkCell(chunk, base, m_state.chunk.topLeftRight);
					    data.bottom[0][0] = a;
					    data.bottom[0][1] = b;
					    data.bottom[1][0] = b;
				    }
				    // loop range:
				    // [0][0][1][0][0]
				    // cells excluded from loop: [1], [-1]
				    for (u32 i = 1; i < n - 1; i++) {
					    // curr is at the center cell of the 3 cell range of bottom[i]
					    Cell curr = chunkCell(chunk, base, xComponent | yComponent);

					    data.bottom[i - 1][2] = curr;
					    data.bottom[i][1] = curr;
					    data.bottom[i + 1][0] = curr;

					    xComponent = tx::ZGridIndexComponentAddX(xComponent, 1u);
				    }
				    // post loop manual assignment for the range the loop cannot cover
				    // last 1 cell
				    {
					    Cell c = chunkCell(chunk, base, m_state.chunk.topRight);
					    data.bottom[n - 1][1] = c;
					    data.bottom[n - 2][2] = c;
					    // note that bottom[n - 1][2] is in bottomRight
				    }
			    },
			    [&](Cell chunk) {
				    data.bottomLeft[1] = chunk;

				    for (u32 i = 0; i < chunkSidelen - 1; i++) {
					    data.bottom[i][0] = chunk;
				    }
			    });

		if constexpr (Neighbors & GridDirection::Left)
			visitChunk(
			    leftIndex,
			    [&](u16* chunk, u32 base) {
				    data.bottomLeft[3] = chunkCell(chunk, base, m_state.chunk.bottomRight);

				    u32 xComponent = m_state.chunk.xComponentUnit;
				    u32 yComponent = tx::ZGridToComponentY(1u);
				    { // pre loop assignment
					    data.left[0][1] = chunkCell(chunk, base, xComponent);
				    }
				    // cells excluded from loop: [-1]
				    for (u32 i = 0; i < chunkSidelen - 2; i++) {
					    // curr is the immediate left neighbor of left[i],
					    // geometrically the upper neighbor
					    Cell curr = chunkCell(chunk, base, xComponent | yComponent);

					    data.left[i][0] = curr;
					    data.left[i + 1][1] = curr;

					    yComponent = tx::ZGridIndexComponentAddY(yComponent, 1u);
				    }
				    { // post loop assignment
					    data.left[chunkSidelen - 2][0] = chunkCell(
					        chunk, base, m_state.chunk.topRight);
				    }
			    },
			    [&](Cell chunk) {
				    data.bottomLeft[3] = chunk;

				    for (u32 i = 0; i < chunkSidelen - 1; i++) {
					    data.left[i][0] = chunk;
				    }
			    });

		if constexpr ((Neighbors & GridDirection::Bottom) &&
		              (Neighbors & GridDirection::Right))
			visitChunk(
			    bottomRightIndex,
			    [&](u16* chunk, u32 base) {
				    data.bottom[chunkSidelen - 2][2] = chunkCell(
				        chunk, base, m_state.chunk.topLeft);
			    },
			    [&](Cell chunk) {
				    data.bottom[chunkSidelen - 2][2] = chunk;
			    });

		if constexpr (Neighbors & GridDirection::Right)
			visitChunk(
			    rightIndex,
			    [&](u16* chunk, u32 base) {
				    u32 xComponent = 0;
				    u32 yComponent = 0;

				    for (u32 i = 0; i < chunkSidelen - 1; i++) {
					    // curr is the bottomRight neighbor of right[i]
					    Cell curr = chunkCell(chunk, base, xComponent | yComponent);

					    data.right[i][0] = curr;

					    yComponent = tx::ZGridIndexComponentAddY(yComponent, 1u);
				    }
			    },
			    [&](Cell chunk) {
				    for (u32 i = 0; i < chunkSidelen - 1; i++) {
					    data.right[i][0] = chunk;
				    }
			    });

		return data;
	}
	/// @param chunkOffset the offset of the index array of the chunk in
	/// chunk.indexArray
	/**
	 * Using plain row-major scaning since the chunk is small enough to be
	 * entirely in the cache, then memory access pattern does not matter, and
	 * the simplicity benefit of edge checking logic is more prefered.
	 */
	void updateCollisionChunkStandard_impl(
	    u32 index, u32 chunkOffset, const EdgeNeighbors& edgeNeighbors) {
		u32 chunkSidelen = gs.chunkSideCellCount();
		u16* chunk = gs.chunk.indexArray.data + chunkOffset;
		u32 chunkBase = gs.master.indexArray[index];

		const auto& [bottom, left, right, bottomLeft] = edgeNeighbors;

		auto makeCell = [chunk, chunkBase](u32 index) {
			return chunkCell(chunk, chunkBase, index);
		};

		// ---------------- Neighbor Update ----------------
		/**
		 * The sequence of updating is:
		 * - bottomLeft
		 * - bottom
		 * - left
		 * - interior
		 * - right
		 * According to memory sequence.
		 */

		const u32 n = chunkSidelen - 1;

		// bottomLeft
		{
			Cell curr = makeCell(0);
			if (curr.begin != curr.end) {
				for (u32 i = 0; i < 4; i++) {
					updateCollisionCellNeighbor_impl(curr, bottomLeft[i]);
				}
			}
		}

		// bottom
		{
			u32 xComponent = 1;
			u32 yComponent = 0;
			Cell prev = makeCell(0);
			for (u32 i = 0; i < n; i++) {
				Cell curr = makeCell(xComponent | yComponent);

				if (curr.begin != curr.end) {
					for (Cell other : bottom[i])
						updateCollisionCellNeighbor_impl(curr, other);
					updateCollisionCellNeighbor_impl(curr, prev);
				}

				prev = curr;
				xComponent = tx::ZGridIndexComponentAddX(xComponent, 1u);
			}
		}

		// left
		{
			u32 xComponent = 0;
			u32 xComponentAdj = 1;
			u32 yComponent = 1u << 1;
			u32 yComponentPrev = 0;

			for (u32 i = 0; i < n; i++) {
				Cell curr = makeCell(xComponent | yComponent);

				if (curr.begin != curr.end) {
					for (Cell other : left[i])
						updateCollisionCellNeighbor_impl(curr, other);
					updateCollisionCellNeighbor_impl(curr, makeCell(xComponent | yComponentPrev));
					updateCollisionCellNeighbor_impl(curr, makeCell(xComponentAdj | yComponentPrev));
				}

				yComponentPrev = yComponent;
				yComponent = tx::ZGridIndexComponentAddY(yComponent, 1u);
			}
		}

		// interior
		{
			const u32 w = chunkSidelen - 2;
			const u32 h = chunkSidelen - 1;

			u32 yComponent = 1u << 1;
			u32 yComponentPrev = 0;

			for (u32 i = 0; i < h; i++) {
				u32 xComponent = 1;
				u32 xComponentPrev = 0;
				u32 xComponentNext = tx::ZGridIndexComponentAddX(xComponent, 1u);
				for (u32 j = 0; j < w; j++) {
					Cell curr = makeCell(xComponent | yComponent);

					if (curr.begin != curr.end) {
						updateCollisionCellNeighbor_impl(
						    curr, makeCell(xComponentNext | yComponentPrev));
						updateCollisionCellNeighbor_impl(
						    curr, makeCell(xComponent | yComponentPrev));
						updateCollisionCellNeighbor_impl(
						    curr, makeCell(xComponentPrev | yComponentPrev));
						updateCollisionCellNeighbor_impl(
						    curr, makeCell(xComponentPrev | yComponent));
					}

					xComponentPrev = xComponent;
					xComponent = xComponentNext;
					xComponentNext = tx::ZGridIndexComponentAddX(xComponent, 1u);
				}
				yComponentPrev = yComponent;
				yComponent = tx::ZGridIndexComponentAddY(yComponent, 1u);
			}
		}

		// right
		{
			u32 xComponent = m_state.chunk.xComponentUnit;
			u32 xComponentAdj = tx::ZGridIndexComponentSubX(
			    m_state.chunk.xComponentUnit, 1u);
			u32 yComponent = 1u << 1;
			u32 yComponentPrev = 0;

			for (u32 i = 0; i < n; i++) {
				Cell curr = makeCell(xComponent | yComponent);

				if (curr.begin != curr.end) {
					for (Cell other : right[i])
						updateCollisionCellNeighbor_impl(curr, other);
					updateCollisionCellNeighbor_impl(curr, makeCell(xComponent | yComponentPrev));
					updateCollisionCellNeighbor_impl(curr, makeCell(xComponentAdj | yComponentPrev));
					updateCollisionCellNeighbor_impl(curr, makeCell(xComponentAdj | yComponent));
				}

				yComponentPrev = yComponent;
				yComponent = tx::ZGridIndexComponentAddY(yComponent, 1u);
			}
		}

		// ---------------- Self Update ----------------

		for (u32 i = 0; i < m_state.chunkSize; i++) {
			updateCollisionCellSelf_impl(makeCell(i));
		}
	}

	// ---------------- ESC Chunk ----------------

	template <u8 Neighbors>
	void updateCollisionChunkESC_impl(u32 index) {
		u32 begin = gs.master.indexArray[index];
		u32 end = gs.master.indexArray[index + 1];
		if (begin == end) return;
		u32 chunkSidelen = gs.chunkSideCellCount();

		auto updateNeighbor = [this, begin, end](
		                          u16* chunk, u32 chunkBase, u32 index) {
			Cell cell = chunkCell(chunk, chunkBase, index);
			updateCollisionCellNeighbor_impl(
			    begin, end, cell.begin, cell.end);
		};
		auto updateNeighborESC = [this, begin, end](u32 index) {
			updateCollisionCellNeighbor_impl(
			    begin, end,
			    gs.master.indexArray[index],
			    gs.master.indexArray[index + 1]);
		};

		// neighbors:
		// - bottom (top strip)
		// - leftButtomCell (bottomRight cell)
		// - bottomLeft (topRight cell)
		// - bottomRight (topLeft cell)

		u32 xComponent = tx::ZGridIndexComponentX(index);
		u32 yComponent = tx::ZGridIndexComponentY(index);
		u32 yComponentBottom = tx::ZGridIndexComponentSubY(index, 1u);
		u32 xComponentLeft = tx::ZGridIndexComponentSubX(index, 1u);
		u32 xComponentRight = tx::ZGridIndexComponentAddX(index, 1u);

		u32 bottomIndex = xComponent | yComponentBottom;
		u32 leftIndex = xComponentLeft | yComponent;
		u32 bottomLeftIndex = xComponentLeft | yComponentBottom;
		u32 bottomRightIndex = xComponentRight | yComponentBottom;

		// bottom
		if constexpr (Neighbors & GridDirection::Bottom) {
			u32 bottomOffset = gs.chunk.offsetArray[bottomIndex];
			if (bottomOffset == tx::InvalidU32) { // is esc
				updateNeighborESC(bottomIndex);
			} else {
				u16* chunk = gs.chunk.indexArray.data + bottomOffset;
				u32 chunkBase = gs.master.indexArray[bottomIndex];
				u32 xComponentNeighbor = 0;
				for (u32 i = 0; i < chunkSidelen; i++) {
					updateNeighbor(chunk, chunkBase,
					               xComponentNeighbor | m_state.chunk.yComponentUnit);
					xComponentNeighbor = tx::ZGridIndexComponentAddX(xComponentNeighbor, 1u);
				}
			}
		}

		// only 3 more to go!
		// this is so much fun yay!!!
		// you can tell I am being extremely sarcastic right now

		// leftBottomCell (left)
		if constexpr (Neighbors & GridDirection::Left) {
			u32 leftOffset = gs.chunk.offsetArray[leftIndex];
			if (leftOffset == tx::InvalidU32) { // is esc
				updateNeighborESC(leftIndex);
			} else {
				u16* chunk = gs.chunk.indexArray.data + leftOffset;
				u32 chunkBase = gs.master.indexArray[leftIndex];
				updateNeighbor(chunk, chunkBase, m_state.chunk.bottomRight);
			}
		}

		// bottomLeft
		if constexpr ((Neighbors & GridDirection::Bottom) &&
		              (Neighbors & GridDirection::Left)) {
			u32 bottomLeftOffset = gs.chunk.offsetArray[bottomLeftIndex];
			if (bottomLeftOffset == tx::InvalidU32) { // is esc
				updateNeighborESC(bottomLeftIndex);
			} else {
				u16* chunk = gs.chunk.indexArray.data + bottomLeftOffset;
				u32 chunkBase = gs.master.indexArray[bottomLeftIndex];
				updateNeighbor(chunk, chunkBase, m_state.chunk.topRight);
			}
		}

		// bottomRight
		if constexpr ((Neighbors & GridDirection::Bottom) &&
		              (Neighbors & GridDirection::Right)) {
			u32 bottomRightOffset = gs.chunk.offsetArray[bottomRightIndex];
			if (bottomRightOffset == tx::InvalidU32) { // is esc
				updateNeighborESC(bottomRightIndex);
			} else {
				u16* chunk = gs.chunk.indexArray.data + bottomRightOffset;
				u32 chunkBase = gs.master.indexArray[bottomRightIndex];
				updateNeighbor(chunk, chunkBase, m_state.chunk.topLeft);
			}
		}

		// finally intra-cell check
		updateCollisionCellSelf_impl(begin, end);
	}


	// ================ Cell Update ================
	// cell update

	void updateCollisionCellSelf_impl(u32 begin, u32 end) {
		for (u32 i = begin; i < end; i++) {
			vec2 pos = m_data.pos[i];
			vec2 vel = m_data.vel[i];
			for (u32 j = i + 1; j < end; j++)
				solveCollision_impl(pos, vel, j);
			m_data.pos[i] = pos;
			m_data.vel[i] = vel;
		}
	}
	void updateCollisionCellSelf_impl(Cell cell) {
		updateCollisionCellSelf_impl(cell.begin, cell.end);
	}

	/// @param view index array view of chunk
	void updateCollisionCellNeighbor_impl(
	    u32 cellBegin, u32 cellEnd, u32 neighborBegin, u32 neighborEnd) {
		if (neighborBegin == neighborEnd) return;
		for (u32 i = cellBegin; i < cellEnd; i++) {
			// cache the pos and vel in local register to avoid extra
			// memory read
			vec2 pos = m_data.pos[i];
			vec2 vel = m_data.vel[i];
			for (u32 j = neighborBegin; j < neighborEnd; j++)
				solveCollision_impl(pos, vel, j);
			m_data.pos[i] = pos;
			m_data.vel[i] = vel;
		}
	}
	void updateCollisionCellNeighbor_impl(Cell cell, Cell neighbor) {
		updateCollisionCellNeighbor_impl(
		    cell.begin, cell.end, neighbor.begin, neighbor.end);
	}

private:
	// ################ Core Physics ################
	// *The almighty solver.*

	// Collision Solver, the core physics logic
	void solveCollision_impl(vec2& pos, vec2& vel, u32 other) {
		//std::cout << "collision ********************************************** ";
		vec2 diff = pos - m_data.pos[other];
		f32 dist2 = tx::lengthsq(diff);
		// merged isColliding to avoid repeative computation of diff
		if (!(dist2 < m_state.ObjectDiameter2)) return;

		f32 dist;
		vec2 nuv;

		if (dist2 > 1e-12f) [[likely]] {
			dist = std::sqrt(dist2);
			nuv = tx::normalize(diff, dist);
		} else {
			// NaN fallback
			dist = 0.0f;
			nuv = vec2{ 0.70710678f, 0.70710678f }; // push on arbitrary axis
		}

		//vec2 relVel = m_data.vel[a] - m_data.vel[b]; // relative velocity
		//f32 nRelVel = dot(relVel, nuv);

		//std::cout << "RelVel Before Overlap Correction: " << findVel_impl(a) - findVel_impl(b) << ' ';
		//std::cout << "Kenetic energy before Solving: " << (sq(findVel_impl(a)) + sq(findVel_impl(b))) * 0.5f << ' ';

		// ---------------- Overlap Correction ----------------
		f32 overlap = (m_param.ObjectRadius * 2 - dist) * 0.5f;
		vec2 push = overlap * nuv;
		// apply push apart
		pos += push;
		vel += push * m_config.CorrectionAlpha;
		m_data.pos[other] -= push;
		m_data.vel[other] -= push * m_config.CorrectionAlpha;

		//std::cout << "RelVel After Overlap Correction: " << findVel_impl(a) - findVel_impl(b) << ' ';

		return;
		// // ---------------- Bounce Impluse ----------------
		// //return;
		// if (nRelVel > 0.0f) return;
		// //if (nRelVel >= -0.001f) return;
		// //if (nRelVel >= 0.0f) return;
		// // nRelVel = std::min(0.0f, nRelVel);
		// // solve bounce
		// f32 bounceImpulse = nRelVel * (1.0f + m_config.Restitution) * 0.5f;
		// //f32 bounceImpulse = nRelVel * m_config.Restitution;
		// vec2 impulseVec = nuv * bounceImpulse;
		// m_data.vel[a] -= impulseVec;
		// m_data.vel[b] += impulseVec;

		// //std::cout << "RelVel After Impulse Application: " << findVel_impl(a) - findVel_impl(b) << ' ';
		// //std::cout << "After: " << (sq(findVel_impl(a)) + sq(findVel_impl(b))) * 0.5f << ' ';
		// //std::cout << '\n';
	}

	void solveCollision_implo(vec2& pos, vec2& vel, u32 other) {
		vec2 otherPos = m_data.pos[other];
		vec2 diff = pos - otherPos;
		f32 dist2 = tx::lengthsq(diff);
		if (!(dist2 < m_state.ObjectDiameter2)) return;

		f32 dist;
		vec2 nuv;
		if (dist2 > 1e-12f) [[likely]] {
			dist = std::sqrt(dist2);
			nuv = diff * (1.0f / dist);
		} else {
			dist = 0.0f;
			nuv = vec2{ 0.70710678f, 0.70710678f };
		}

		// 1. Positional correction
		f32 overlap = (m_state.ObjectDiameter - dist) * 0.5f;
		vec2 push = nuv * overlap;
		pos += push;
		m_data.pos[other] = otherPos - push;

		// 2. Load otherVel once into a register
		vec2 otherVel = m_data.vel[other];
		f32 nRelVelBefore = tx::dot(vel - otherVel, nuv);

		// 3. Base velocity change from CorrectionAlpha
		f32 velPushScalar = overlap * m_config.CorrectionAlpha;

		// 4. Algebraic shortcut: skip the 2nd dot() and combine the impulse
		if (nRelVelBefore < 0.0f) {
			f32 e = (nRelVelBefore < 0.00000008) ? 0.1f : 0.0f;
			f32 targetRelVel = -e * nRelVelBefore;
			f32 nRelVelAfter = nRelVelBefore + 2.0f * velPushScalar;
			f32 deltaVel = targetRelVel - nRelVelAfter;

			if (deltaVel > 0.0f) {
				velPushScalar += deltaVel * 0.5f;
			}
		}

		// 5. Single velocity write for both bodies
		vec2 velPush = nuv * velPushScalar;
		vel += velPush;
		m_data.vel[other] = otherVel - velPush;
	}
};

inline void Engine::TaskGSChunkProcessorWorker::Argument::operator()() {
	static_cast<Engine::GridSystem_impl::ChunkGrid_impl*>(chunkPtr)
	    ->constructChunkProcessProcessorWorker_impl(contextIndex);
}
template <u8 GCT>
inline void Engine::TaskCUProcessChunkGroup<GCT>::Argument::operator()() {
	static_cast<Engine*>(enginePtr)
	    ->updateCollisionChunkGroup_impl<GCT>(index);
}
inline void Engine::TaskPUWorker::Argument::operator()() {
	static_cast<Engine*>(enginePtr)
	    ->updatePhysicsWorker_impl(begin, end);
}

} // namespace tx::ParticleDynamics

/**
 * Proposals:
 * - [P02] Ensure all buffer's Cache line alignment
 * - [P03] Arena and huge page
 * - [P04] Parallelize meta construction
 * - [P05] Branchless TaskGSConstructSourceCompose / AVX-512 vpcompressd
 * - [I01] (defeated) Align invalid object with cache line - begin offset
 * Grid System:
 * - [P01] (adopted) instead of making a grid system array, rearrange the position array
 *   directly. Effectively sorting the position buffer.
 * - [P06] (defeated) polar coordinate grid system - a circle range
 * - [P07] cell-local position to increase floating point accuracy
 * - [P08] (adopted) 2-level recursive grid for bigger coverage while mitigating cache explosion
 * - [P09] (adopted) Replace immediate sorter callback with a source index array and
 *         expose it directly to allow per buffer copy
 * - [P10] (adopted) Reuse buffers from master grid in chunk grid
 * Collision Update:
 * - [P11] In chunk level, perform cell self solving with morton order first,
 *         then do neighbors, thus loading the entire chunk into cache linearly
 */