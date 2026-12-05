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
	u32 SubstepCount = 8;
	u32 ThreadCount = 20;
	f32 ObjectRadius = 0.008f;
};
// all configuration that are not required to construct the engine
struct EngineConfig {
	f32 Gravity = 0.0001f;
	f32 Friction = 0.999f;
	f32 Restitution = 0.9f;
	f32 CorrectionAlpha = 0.8f;
};

class Engine {
public:
	Engine(EngineParameters param, EngineConfig config)
	    : m_param(param.SubstepCount, param.ObjectRadius),
	      m_data(tx::AlternatingBuffer<vec2>(param.MaxEntityCount),
		         tx::AlternatingBuffer<vec2>(param.MaxEntityCount),
		         std::vector<vec2>(param.MaxEntityCount)),
	      m_config(config), m_threads(param.ThreadCount),
	      m_distor(m_threads),
	      m_gs(param.MaxEntityCount, m_param.ObjectRadius,
		       m_threads, m_state.threadStatusCounter.get()) {}

	Engine(const Engine& other) = delete;
	Engine& operator=(const Engine& other) = delete;
	Engine(Engine&& other) = delete;
	Engine& operator=(Engine&& other) = delete;

public:
	// ################ Main Loop Interface ################

	void update() { update_impl(m_param.SubstepCount); }

	template <std::invocable<std::span<const vec2>> Func>
	void draw(Func&& f) {
		f(std::span(m_data.pos.begin(), m_data.pos.begin() + m_state.objectCount));
	}

public:
	// ################ Public Interface ################

	EngineConfig& config() { return m_config; }

	u32 createObject(vec2 pos, vec2 initVel = tx::Origin) {
		m_data.pos[m_state.objectCount] = pos;
		m_data.vel[m_state.objectCount] = initVel;
		m_state.objectCount++;
		return m_state.objectCount - 1;
	}

	void applyImpulse(vec2 pos, f32 radius, f32 intensity) {
		for (u32 i = 0; i < m_state.objectCount; i++) {
			if (isColliding(m_data.pos[i], pos, radius)) {
				vec2 nuv = tx::normalize(m_data.pos[i] - pos);
				m_data.acc[i] += nuv * intensity;
			}
		}
	}

	// default to clock-wise. set magnitude to negative for counter-clockwise
	void applyRotationalForce(f32 magnitude, vec2 center = tx::Origin) {
		for (u32 i = 0; i < m_state.objectCount; i++)
			m_data.acc[i] += tx::rightPerp(tx::normalize(center - m_data.pos[i])) * magnitude;
	}

private:
	// ################ Runtime Data ################

	// determinded at construction
	struct Parameters_impl {
		u32 SubstepCount;
		f32 ObjectRadius;
	} m_param;

	struct Data_impl {
		tx::AlternatingBuffer<vec2> pos;
		tx::AlternatingBuffer<vec2> vel;
		std::vector<vec2> acc;
		// std::vector<u32> ids; // ID of objects to adapt sorting
	} m_data;

	struct State_impl {
		u32 objectCount = 0;
		std::unique_ptr<std::atomic<u32>> threadStatusCounter =
		    std::make_unique<std::atomic<u32>>(0);
	} m_state;

	EngineConfig m_config;

private:
	// ################ Grid System Callable Helpers ################

	// Sort the arrays according to the result of grid system update
	// for grid system construct secondary sort
	struct GridSystemBufferSorter_impl {
		Data_impl* m_data;
		void operator()(u32 prev, u32 curr) {
			m_data->pos.buffer(1)[curr] = m_data->pos.buffer(0)[prev];
			m_data->vel.buffer(1)[curr] = m_data->vel.buffer(0)[prev];
		}
	};

private:
	// ################ Concurrency ################

	struct TaskGSConstructSourceGridPos {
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
			return tx::toCoord<u32>((pos + vec2(1.0f)) * 0.5f * SideCellCount);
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

	struct TaskGSConstructSourceCompose {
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

	struct TaskGSConstructPrimarySortBucketIndex {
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

	struct TaskGSConstructPrimarySortSort {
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

	struct TaskGSConstructSecondarySortBucketElementCount {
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

	struct TaskGSConstructSecondarySortBucketIndexSum {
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

	struct TaskGSConstructSecondarySortBucketIndexPSA {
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

	struct TaskGSConstructSecondarySortSort {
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

	struct TaskGSConstructSecondarySortIndexArraySum {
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

	struct TaskGSConstructSecondarySortIndexArrayPSA {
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
	    TaskGSConstructSourceGridPos,
	    TaskGSConstructSourceCompose,
	    TaskGSConstructPrimarySortBucketIndex,
	    TaskGSConstructPrimarySortSort,
	    TaskGSConstructSecondarySortBucketElementCount,
	    TaskGSConstructSecondarySortBucketIndexSum,
	    TaskGSConstructSecondarySortBucketIndexPSA,
	    TaskGSConstructSecondarySortSort,
	    TaskGSConstructSecondarySortIndexArraySum,
	    TaskGSConstructSecondarySortIndexArrayPSA>;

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
	static void threadAssignFenced_impl(Distributor& distor,
	                                    std::atomic<u32>* counter,
	                                    auto... args) {
		distor.assign<Func..., TaskFence>(
		    args..., TaskFence::Argument{ counter });
	}

	template <class Func>
	static void threadRunFencedProcess_impl(std::atomic<u32>* counter,
	                                        u32 threadCount, Func&& f) {
		counter->store(threadCount, std::memory_order_release);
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
	// ################ Physics Logic Utility ################

	static bool isColliding(vec2 a, vec2 b, f32 dist) {
		return lengthsq(a - b) < sq(dist);
		//return sq(a.x - b.x) + sq(a.y - b.y) < sq(dist);
	}
	bool isColliding(u32 a, u32 b) {
		return isColliding(m_data.pos[a], m_data.pos[b], m_param.ObjectRadius * 2);
	}
	static f32 sub_abs_cap(f32 v, f32 sub) {
		if (std::abs(v) < std::abs(sub)) return 0.0f;
		return v - sub;
	}
	static vec2 applyAirResistance(vec2 vel) {
		vec2 uv = normalize(vel);
		return vec2(sub_abs_cap(vel.x, uv.x * 0.0002f),
		            sub_abs_cap(vel.y, uv.y * 0.0002f));
	}

private:
	// ################ Grid System ################

	class GridSystem_impl {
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
			              lastPowTwo(static_cast<u32>(std::ceil(1.0 / ObjectRadius)));
			          u32 exponent = std::bit_width(aggregateSideCellCount);
			          u32 cutoff = findMasterChunkRatioCutoff_impl(exponent);
			          return Context_impl(
			              threads, Distributor(threads), counter,
			              aggregateSideCellCount,
			              u32{ 1 } << cutoff,
			              u32{ 1 } << (exponent - cutoff));
		          }()),
		      m_master(MaxEntityCount, &m_context) {}

		u32 findMasterChunkRatioCutoff_impl(u32 exponent) {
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
			case 9:  return 8u;  break; // gn == 512;   min radius = 0.000976563
			case 10: return 8u;  break; // gn == 1024;  min radius = 0.000488282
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

		template <class T>
		tx::PackedPartedView<T> view(T* ptr) {
			return {};
		}
		tx::PackedPartedMetaView metaView() {
			return {};
		}
		std::span<u32> index() {
			return {};
		}
		u32 objectCount() { return {}; }


		u32 aggregateSideCellCount() const { return m_context.AggregateSideCellCount; }
		u32 masterSideCellCount() const { return m_context.MasterSideCellCount; }
		u32 chunkSideCellCount() const { return m_context.ChunkSideCellCount; }

	public:
		// ================ Public Interface ================

		void update(std::span<const vec2> posBuffer) {
			m_master.update(posBuffer);
		}

	private:
		// ================ Data Types ================

		// dynamic buffer that consist a element count member
		template <class T>
		struct DBuffer : public tx::BasicStorage<T> {
			using BasicStorage<T>::BasicStorage;
			u32 count = 0;
		};
		template <class T>
		using SBuffer = tx::BasicStorage<T>;
		// constant buffer containing value init once at startup
		template <class T>
		using CBuffer = tx::BasicStorage<T>;

	private:
		// ================ Meta Data ================

		struct Context_impl {
			std::span<Thread> threads;
			Distributor distor;
			std::atomic<u32>* threadStatusCounter = nullptr;

			u32 AggregateSideCellCount = 0;
			u32 MasterSideCellCount = 0;
			u32 ChunkSideCellCount = 0;
		} m_context;

	private:
		// ================ Master Grid ================

		class MasterGrid_impl {
		public:
			MasterGrid_impl(
			    u32 MaxEntityCount, Context_impl* context)
			    : m_context(context) {
				initState_impl();
				initBuffers_impl(
				    MaxEntityCount,
				    m_context->MasterSideCellCount,
				    context->threads.size());
				initConstBuffers_impl();
			}

		public:
			void update(std::span<const vec2> posBuffer) {
				m_source.pos = posBuffer;
				construct_impl();
			}

		public:
			// ================ Interface Data ================

			// master index array
			// mapping index range in position array of each chunk
			std::vector<u32> indexArray;
			// destination array, aligned to new position array sorted in grid
			// order, mapped by master index array, storing source index from
			// previous position array
			std::vector<u32> destArray;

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

				SBuffer<u32> sourcePSABase;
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
				m_state.RadixDigit = std::bit_width(m_context->MasterSideCellCount - 1);
			}

			void initBuffers_impl(u32 n, u32 gn, u32 t) {
				indexArray.resize(sq(gn) + 1);
				destArray.resize(n);

				m_data.sourcePSABase = SBuffer<u32>(t + 1);
				m_data.sourcePSABase.data[0] = 0;
				m_data.sourceGridPosRaw = DBuffer<u32>(n);
				m_data.sourceGridPos = DBuffer<u32>(n);
				m_data.sourceObjectID = DBuffer<u32>(n);
				m_data.primarySortBucket = DBuffer<u32>(n);
				m_data.primarySortObjectID = DBuffer<u32>(n);
				m_data.primarySortBucketIndex = SBuffer<u32>(
				    m_state.RadixBucketCount * t + 2);
				m_data.primarySortBucketIndex.data[0] = 0;
				m_data.secondarySortBucketIndex = SBuffer<u32>(
				    m_state.RadixBucketCount * t);
				m_data.secondarySortBucketIndexSum = SBuffer<u32>(
				    m_state.RadixBucketCount);
				m_data.secondarySortDistribution = CBuffer<u32>(t);
				m_data.secondarySortIndexArraySum = SBuffer<u32>(t);
			}
			void initConstBuffers_impl() {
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
				m_context->distor.reset();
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
					    threadAssignFenced_impl<TaskGSConstructSourceGridPos>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSConstructSourceGridPos::Argument{
					            m_source.pos.data() + begin,
					            m_data.sourceGridPosRaw.data + begin, end - begin,
					            m_context->MasterSideCellCount });
				    });
			}
			void constructSourceMeta_impl() {
				// DevNote: potential optimization: multi-thread
				tx::distributePartitions(
				    m_data.sourceGridPosRaw.count, m_context->threads.size(),
				    [this](u32 begin, u32 end, u32 tIndex) {
					    // count valid grid pos in range and construct psa
					    tIndex++;
					    u32 acc = 0;
					    for (u32 i = begin; i < end; i++) {
						    acc += m_data.sourceGridPosRaw.data[i] != u32{ 0xFFFFFFFF };
					    }
					    m_data.sourcePSABase.data[tIndex] =
					        m_data.sourcePSABase.data[tIndex - 1] + acc;
				    });
				m_data.sourceGridPos.count =
				    m_data.sourcePSABase.data[m_data.sourcePSABase.size - 1];
				m_data.sourceObjectID.count = m_data.sourceGridPos.count;
			}
			void constructSourceCompose_impl() {
				dispatchProcess_impl(
				    m_data.sourceGridPosRaw.count, [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<TaskGSConstructSourceCompose>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSConstructSourceCompose::Argument{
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
					    threadAssignFenced_impl<TaskGSConstructPrimarySortBucketIndex>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSConstructPrimarySortBucketIndex::Argument{
					            m_state.RadixDigit, m_state.RadixBucketCount,
					            begin, m_data.sourceGridPos.data + begin, end - begin,
					            m_data.primarySortBucketIndex.data + 1 +
					                tIndex * m_state.RadixBucketCount });
				    });

				// random patch from Gemini
				m_data.primarySortBucketIndex
				    .data[m_context->threads.size() *
					          m_state.RadixBucketCount +
					      1] = m_data.sourceGridPos.count;
			}
			// sorting
			void constructParimarySortSort_impl() {
				dispatchProcess_impl(
				    m_data.sourceGridPos.count, [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<TaskGSConstructPrimarySortSort>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSConstructPrimarySortSort::Argument{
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
						    threadAssignFenced_impl<TaskGSConstructSecondarySortBucketElementCount>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSConstructSecondarySortBucketElementCount::Argument{
						            m_state.RadixDigit, m_state.RadixBucketCount,
						            m_data.primarySortBucketIndex.data, begin,
						            m_data.secondarySortDistribution.data[i],
						            m_data.secondarySortDistribution.size,
						            m_data.primarySortBucket.data,
						            m_data.secondarySortBucketIndex.data +
						                i * m_state.RadixBucketCount,
						            indexArray.data() });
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
						    threadAssignFenced_impl<TaskGSConstructSecondarySortBucketIndexSum>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSConstructSecondarySortBucketIndexSum::Argument{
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
						    threadAssignFenced_impl<TaskGSConstructSecondarySortBucketIndexPSA>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSConstructSecondarySortBucketIndexPSA::Argument{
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
						    threadAssignFenced_impl<TaskGSConstructSecondarySortSort>(
						        m_context->distor, m_context->threadStatusCounter,
						        TaskGSConstructSecondarySortSort::Argument{
						            m_state.RadixBucketCount,
						            m_data.primarySortBucketIndex.data + begin,
						            m_data.secondarySortDistribution.data[i],
						            static_cast<u32>(m_data.secondarySortDistribution.size),
						            m_data.primarySortBucket.data,
						            m_data.primarySortObjectID.data,
						            m_data.secondarySortBucketIndex.data +
						                i * m_state.RadixBucketCount,
						            destArray.data() });
						    begin += m_data.secondarySortDistribution.data[i];
					    }
				    });
			}
			// construct psa of index array
			void constructSecondarySortIndexArray_impl() {
				dispatchProcessAligned_impl(
				    indexArray.size(), tx::CacheLineCapacity<u32>,
				    [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<
					        TaskGSConstructSecondarySortIndexArraySum>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSConstructSecondarySortIndexArraySum::Argument{
					            indexArray.data() + begin, end - begin,
					            m_data.secondarySortIndexArraySum.data + tIndex });
				    });
				u32 acc = 0;
				for (u32 i = 0; i < m_data.secondarySortIndexArraySum.size; i++) {
					u32 old = acc;
					acc += m_data.secondarySortIndexArraySum.data[i];
					m_data.secondarySortIndexArraySum.data[i] = old;
				}
				dispatchProcessAligned_impl(
				    indexArray.size(), tx::CacheLineCapacity<u32>,
				    [this](u32 begin, u32 end, u32 tIndex) {
					    threadAssignFenced_impl<
					        TaskGSConstructSecondarySortIndexArrayPSA>(
					        m_context->distor, m_context->threadStatusCounter,
					        TaskGSConstructSecondarySortIndexArrayPSA::Argument{
					            indexArray.data() + begin, end - begin,
					            *(m_data.secondarySortIndexArraySum.data + tIndex) });
				    });
				indexArray.back() = m_data.sourceGridPos.count;
			}
		} m_master;

	private:
		// ================ Chunk Grid ================

		// manager of all chunks
		class ChunkGrid_impl {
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
			 * Since 
			 */

		public:
			void update() {}



		public:
			// mapping the offset of each chunk in chunk index array
			std::vector<u32> chunkOffsetArray;
			// the array of all index arrays of all chunks (arena)
			std::vector<u16> chunkIndexArray;
		} m_chunk;





	private:
		// ================ Local Helpers ================

		template <class Func>
		void dispatchProcess_impl(u32 size, Func&& f) {
			threadDispatchProcess_impl(
			    size, m_context.threadStatusCounter,
			    m_context.threads.size(), std::forward<Func>(f));
		}
		template <class Func>
		void dispatchProcessAligned_impl(u32 size, u32 align, Func&& f) {
			threadDispatchProcessAligned_impl(
			    size, m_context.threadStatusCounter,
			    m_context.threads.size(), align, std::forward<Func>(f));
		}

	private:
	} m_gs;

private:
	// ################ Grid System Bridging ################

	void updateGS_impl() {
		m_gs.update(std::span(
		    m_data.pos.data(), m_data.pos.data() + m_state.objectCount));

		m_state.objectCount = m_gs.objectCount();
		m_data.pos.swap();
		m_data.vel.swap();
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
	// ################ Logic Implementation ################

	void update_impl(u32 substep) {
		f32 dt = 1.0f / static_cast<f32>(substep);
		while (substep--) {
			updateGravity_impl();
			updateObject_impl(dt);

			//checkGSValid_impl(); // DevNote: debug
			updateGS_impl();
			updateCollision_impl();

			//// find kenetic energy sum
			//f32 acc = 0.0;
			//for (u32 i = 0; i < m_state.objectCount; i++) {
			//	acc += tx::lengthsq(findVel_impl(i));
			//}
			//std::cout << counter++ << "\t" << std::fixed << std::setprecision(7) << acc * 0.5f << '\n';
		}
	}

	// ================ Update Collision ================

	enum GridCellNeighbor : u8 {
		// clang-format off
		Left     = 1 << 0,
		TopLeft  = 1 << 1,
		Top      = 1 << 2,
		TopRight = 1 << 3,
		All = Left | TopLeft | Top | TopRight
		// clang-format on
	};
	template <u8 V>
	using u8_constant = std::integral_constant<u8, V>;

	template <u8 Mask, typename Func>
	inline void iterateGridCellNeighbor(
	    uvec2 pos, u8_constant<Mask>, Func&& f) {
		// clang-format off
		if constexpr (Mask & Left)     f(uvec2{ pos.x - 1, pos.y     });
		if constexpr (Mask & TopLeft)  f(uvec2{ pos.x - 1, pos.y + 1 });
		if constexpr (Mask & Top)      f(uvec2{ pos.x,     pos.y + 1 });
		if constexpr (Mask & TopRight) f(uvec2{ pos.x + 1, pos.y + 1 });
		// clang-format on
	}

	template <u8 Mask>
	void updateCollisionGrid_impl(uvec2 gridPos) {
		u32 index = tx::ZGridToIndex(gridPos);
		tx::PackedPartedMetaView view = m_gs.metaView();
		//if (view.empty(index)) return; // DevNote: benchmark
		iterateGridCellNeighbor(
		    gridPos, u8_constant<Mask>{}, [this, index, view](uvec2 other) {
			    u32 oindex = tx::ZGridToIndex(other);
			    for (u32 j = view.begin(oindex); j < view.end(oindex); j++) {
				    for (u32 i = view.begin(index); i < view.end(index); i++) {
					    if (isColliding(i, j)) solveCollision_impl(i, j);
				    }
			    }
		    });
		for (u32 j = view.begin(index); j < view.end(index); j++) {
			for (u32 i = j + 1; i < view.end(index); i++) {
				if (isColliding(i, j)) solveCollision_impl(i, j);
			}
		}
	}

	void updateCollision_impl() {
		const u32 n = m_gs.aggregateSideCellCount();
		for (u32 x = 1; x < n - 1; x++)
			for (u32 y = 0; y < n - 1; y++)
				updateCollisionGrid_impl<GridCellNeighbor::All>({ x, y });
		for (u32 x = 1; x < n; x++)
			updateCollisionGrid_impl<GridCellNeighbor::Left>({ x, n - 1 });
		for (u32 y = 0; y < n - 1; y++) {
			updateCollisionGrid_impl<
			    GridCellNeighbor::Top | GridCellNeighbor::TopRight>({ 0, y });
			updateCollisionGrid_impl<
			    GridCellNeighbor::Top | GridCellNeighbor::TopLeft | GridCellNeighbor::Left>(
			    { n - 1, y });
		}
		updateCollisionGrid_impl<0>({ 0, n - 1 });
	}
	void applyCorrection_impl(u32 id, vec2 push) {
		m_data.pos[id] += push;
		m_data.vel[id] += push;
	}
	// Collision Solver, the core physics logic
	void solveCollision_impl(u32 a, u32 b) {
		//std::cout << "collision ********************************************** ";
		vec2 diff = m_data.pos[a] - m_data.pos[b];
		f32 dist = tx::length(diff);
		vec2 nuv = tx::normalize(diff, dist);

		//vec2 relVel = m_data.vel[a] - m_data.vel[b]; // relative velocity
		//f32 nRelVel = dot(relVel, nuv);

		//std::cout << "RelVel Before Overlap Correction: " << findVel_impl(a) - findVel_impl(b) << ' ';
		//std::cout << "Kenetic energy before Solving: " << (sq(findVel_impl(a)) + sq(findVel_impl(b))) * 0.5f << ' ';

		// ---------------- Overlap Correction ----------------
		f32 overlap = (m_param.ObjectRadius * 2 - dist) * 0.5f;
		vec2 push = overlap * nuv;
		// apply push apart
		m_data.pos[a] += push;
		m_data.vel[a] += push * m_config.CorrectionAlpha;
		m_data.pos[b] -= push;
		m_data.vel[b] -= push * m_config.CorrectionAlpha;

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

	// ================ Update Verlet ================

	bool lastIsPositive = true;
	u32 intervalCounter = 0;
	void updateObject_impl(f32) {
		for (u32 i = 0; i < m_state.objectCount; i++) {
			m_data.vel[i] = m_data.vel[i] * m_config.Friction + m_data.acc[i];
			m_data.pos[i] += m_data.vel[i];

			//std::cout << vel + m_data.acc[i] * sq(dt) << ' ';
			//if (lastIsPositive) {
			//	if (delta.x < 0 && delta.y < 0) {
			//		lastIsPositive = false;
			//		std::cout << "Positive extreme: " << m_data.prevPos[i]
			//		          << "Interval: " << intervalCounter << '\n';
			//		intervalCounter = 0;
			//	}
			//} else {
			//	if (delta.x >= 0 && delta.y >= 0) {
			//		lastIsPositive = true;
			//		std::cout << "Negative extreme: " << m_data.prevPos[i]
			//		          << "Interval: " << intervalCounter << '\n';
			//		intervalCounter = 0;
			//	}
			//}
			//intervalCounter++;
			m_data.acc[i] = tx::Origin;
		}
		//std::cout << '\n';
	}

	// ================ Update Gravity ================

	void updateGravity_impl_bak() {
		constexpr f32 eps2 = 0.05f * 0.05f; // Macro softening radius for 2.0x2.0 world

		for (u32 i = 0; i < m_state.objectCount; i++) {
			vec2 v = -m_data.pos[i]; // Vector pointing toward origin
			f32 dist2 = lengthsq(v);

			// a = G * v / (dist^2 + eps^2)^(3/2)
			f32 softened = dist2 + eps2;
			f32 inv_denom = 1.0f / (softened * std::sqrt(softened));

			// ACCUMULATE ACCELERATION. Notice: NO dt, and DO NOT touch pos!
			m_data.acc[i] += v * (m_config.Gravity * inv_denom);
		}
		////std::cout << counter << '\n';
	}
	void updateGravity_impl() {
		for (u32 i = 0; i < m_state.objectCount; i++) {
			vec2 nuv = tx::normalize(-m_data.pos[i]);
			m_data.acc[i] += nuv * m_config.Gravity;
		}
	}
	void updateGravity_impl_per() {
		constexpr f32 eps2 = 0.05f * 0.05f; // Macro softening radius for 2.0x2.0 world
		for (u32 i = 0; i < m_state.objectCount; i++) {
			// calculate the gravitational acceleration of i
			for (u32 j = 0; j < m_state.objectCount; j++) {
				if (i == j) continue;
				vec2 delta = m_data.pos[j] - m_data.pos[i];
				f32 dist2 = lengthsq(delta);
				// also guards i == j
				//if (dist2 <= sq(m_param.ObjectRadius * 2.0)) continue;
				vec2 nuv = normalize(delta);
				m_data.acc[i] += nuv * (m_config.Gravity / (dist2 + eps2));
			}
		}
	}
};

} // namespace tx::ParticleDynamics

/**
 * TODO:
 * - [P02] Ensure all buffer's Cache line alignment
 * - [P03] Arena and huge page
 * - [P04] Parallelize meta construction
 * - [P05] Branchless TaskGSConstructSourceCompose / AVX-512 vpcompressd
 * - [I01] Align invalid object with cache line - begin offset
 * Grid System:
 * - [P01] (adopted) instead of making a grid system array, rearrange the position array
 *   directly. Effectively sorting the position buffer.
 * - [P06] polar coordinate grid system - a circle range
 * - [P07] cell-local position to increase floating point accuracy
 * - [P08] (adopted) 2-level recursive grid for bigger coverage while mitigating cache explosion
 * - [P09] (adopted) Replace immediate sorter callback with a source index array and
 *         expose it directly to allow per buffer copy
 * - [P10] Reuse buffers from master grid in chunk grid
 */