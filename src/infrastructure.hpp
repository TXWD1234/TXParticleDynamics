// Copyright (c) 2026 TXParticleDynamics. Licensed under the MIT License.

#pragma once
#include "tx/impl/allocator.hpp"
#include "tx/impl/basic_storage.hpp"
#include "tx/impl/data_utils.hpp"
#include "tx/impl/geometry.hpp"
#include "tx/impl/numeric_utils.hpp"
#include "tx/impl/parted_view.hpp"
#include "tx/basic_types.hpp"
#include "tx/exception.hpp"
#include "tx/type_traits.hpp"
#include "tx/upset.hpp"
#include "utility.hpp"
#include <GLFW/glfw3.h>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

// ################################################
// $$$$$$$$$$$$$$$$ Infrasturcture $$$$$$$$$$$$$$$$
// ################################################

namespace tx {

// =============================================
// **************** Concurrency ****************
// =============================================

/**
 * Single-Producer-Single-Consumer Queue built for concurrency
 */
template <std::move_constructible T, tx::allocator Allocator = std::allocator<T>>
class SPSCQueue {
	/**
     * Assumptions this data structures make:
     * - push() is always called by a single thread (producer thread)
     * - pull() is always called by a single thread (consumer thread)
     */

	/**
     * Conventions this data structure expects user to follow:
     * - The queue must be destroyed after the threads are joined. Implying the
     *   queue to be declared before the thread in the parent class.
     */

	/**
     * For implementation details, the established convention is:
     * - Producer thread owns m_state.producer, and the end of the buffer
     * - Consumer thread owns m_state.consumer, and the front of the buffer
     */

	/**
     * To break pull() from deadlocking in empty queue, push a sentinel value.
     */

public:
	SPSCQueue(u32 size, Allocator alloc = Allocator{}) {
		// Pow2 check for ring buffer
		if (!tx::isPowTwo(size)) {
			impl::assert_impl(
			    [] { return false; },
			    [=] {
				    return std::format(
				        "Bad construction. Argument `bufferSize` must be a "
				        "power of 2. bufferSize = {}",
				        size);
			    });
		} else {
			m_storage = tx::BasicStorage<T, Allocator>(size, alloc);
		}
	}

public:
	// ================ Public Interface ================

	template <class... Args>
	    requires std::constructible_from<T, Args...>
	void push(Args&&... args) {
		u32 end = m_state.producer.end.load(std::memory_order_relaxed);
		while (end - m_state.producer.begin >= m_storage.size) {
			u32 oldBegin = m_state.producer.begin;
			m_state.producer.begin =
			    m_state.consumer.begin.load(std::memory_order_acquire);
			m_state.producerSleeping.store(true, std::memory_order_seq_cst);
			m_state.consumer.begin.wait(oldBegin, std::memory_order_seq_cst);
			m_state.producerSleeping.store(false, std::memory_order_release);
		}

		std::construct_at(end_impl(end), std::forward<Args>(args)...);
		m_state.producer.end.store(end + 1, std::memory_order_seq_cst);
		// notify only if the consumer is currently sleeping and it gets the
		// it out of empty state
		if (m_state.consumerSleeping.load(std::memory_order_seq_cst))
			m_state.producer.end.notify_one();
	}

	T pull() {
		u32 begin = m_state.consumer.begin.load(std::memory_order_relaxed);
		while (m_state.consumer.end - begin == 0) {
			u32 oldEnd = m_state.consumer.end;
			m_state.consumer.end =
			    m_state.producer.end.load(std::memory_order_acquire);
			m_state.consumerSleeping.store(true, std::memory_order_seq_cst);
			m_state.producer.end.wait(oldEnd, std::memory_order_seq_cst);
			m_state.consumerSleeping.store(false, std::memory_order_release);
		}

		T* ptr = begin_impl(begin);
		T ret = std::move(*ptr);
		std::destroy_at(ptr);
		m_state.consumer.begin.store(begin + 1, std::memory_order_seq_cst);
		// notify only if the producer is currently sleeping and it gets the
		// it out of full state
		if (m_state.producerSleeping.load(std::memory_order_seq_cst))
			m_state.consumer.begin.notify_one();
		return ret;
	}

private:
	// ================ Ring Buffer Implementation ================
	// Re-implementing ring buffer here because access to the foundational
	// indices are required.

	tx::BasicStorage<T, Allocator> m_storage;

	alignas(CacheLineSize) struct {
		alignas(CacheLineSize) struct {
			std::atomic<u32> begin = 0;
			u32 end = 0; // cached value
		} consumer;
		alignas(CacheLineSize) std::atomic<bool> consumerSleeping = false;

		alignas(CacheLineSize) struct {
			std::atomic<u32> end = 0;
			u32 begin = 0; // cached value
		} producer;
		alignas(CacheLineSize) std::atomic<bool> producerSleeping = false;
	} m_state;

private:
	template <class Self>
	tx::const_propagate<Self, T>* begin_impl(this Self&& self, u32 begin) {
		return self.m_storage.data +
		       impl::findPowTwoWrappedPhysIndex(begin, self.m_storage.size);
	}
	T* end_impl(u32 end) {
		return m_storage.data +
		       impl::findPowTwoWrappedPhysIndex(end, m_storage.size);
	}

	bool producer_empty_impl() {
		return m_state.producer.end.load(std::memory_order_relaxed) -
		           m_state.consumer.begin.load(std::memory_order_acquire) ==
		       0;
	}
};

template <class Argument, class... TArgs>
    requires(
        std::movable<Argument> && std::is_default_constructible_v<Argument> &&
        impl::ForwardLastAllocArgRemainder<TArgs...>::apply(
            []<class... Args>(tx::type_list_t<Args...>) {
	            return tx::satisfies_all<decltype([]<class Arg>(
	                                                  std::type_identity<Arg>) {
		                                     return std::invocable<Arg, Argument&>;
	                                     }),
				                         Args...>;
            }))
class TaskThread {
	/**
     * This class is design for non-trivial tasks. Pushing frequently with
     * trivially done tasks is discouraged.
     */

	/**
     * DevNote: should I support stateful lambdas?
     */
private:
	// ================ Type Traits ================

	using TaskFunc = typename tx::type_list_append_t<
	    impl::ForwardLastAllocArgRemainder<TArgs...>,
	    tx::Nothing>::template apply_t<std::variant>;
	struct Task {
		TaskFunc f;
		Argument arg;
	};
	using Allocator = impl::ParseLastAllocArg<std::allocator<Task>, TArgs...>;

private:
	// ================ Worker Function ================

	// @return continue or not
	bool executeTask_impl(Task task) {
		return std::visit(
		    [&](auto& f) {
			    if constexpr (
			        std::same_as<std::remove_cvref_t<decltype(f)>, tx::Nothing>)
				    return false;
			    else {
				    f(task.arg);
				    return true;
			    }
		    },
		    task.f);
	}

	void worker_impl() {
		while (executeTask_impl(m_queue.pull())) {}
	}

public:
	// ================ Lifetime ================

	TaskThread(u32 queueCapacity = 256, const Allocator& alloc = Allocator{})
	    : m_queue(queueCapacity, alloc), m_thread([this] { worker_impl(); }) {}

	/**
     * Shutdown behavior: Finish executing all the queued tasks and then
     * shutdown
     */
	~TaskThread() {
		m_queue.push(Task{ TaskFunc{ tx::Nothing{} }, Argument{} });
		if (m_thread.joinable())
			m_thread.join();
	}

	TaskThread(const TaskThread& other) = delete;
	TaskThread& operator=(const TaskThread& other) = delete;
	TaskThread(TaskThread&& other) = delete;
	TaskThread& operator=(TaskThread&& other) = delete;

public:
	// ================ Public Interface ================

	// can only be called in one thread (producer thread)
	template <class... Func>
	    requires tx::satisfies_all<
	        decltype([]<class F>(std::type_identity<F>) {
		        return impl::ForwardLastAllocArgRemainder<TArgs...>::apply(
		            []<class... Tasks>(tx::type_list_t<Tasks...>) {
			            return tx::satisfies_any<
			                decltype([]<class Task>(std::type_identity<Task>) {
				                return std::same_as<Task, F>;
			                }),
			                Tasks...>;
		            });
	        }),
	        Func...>
	void assign(std::convertible_to<Argument> auto... arg)
	    requires(sizeof...(arg) == sizeof...(Func))
	{ (m_queue.push(Task{ Func{}, std::move(arg) }), ...); }

private:
	// ================ Members ================

	SPSCQueue<Task, Allocator> m_queue;
	std::thread m_thread;
};

// Func(begin, end) / Func(begin, end, threadIndex)
template <class Func>
    requires std::invocable<Func, u32, u32> ||
	         std::invocable<Func, u32, u32, u32>
void distributePartitions(u32 size, u32 partCount, Func&& f) {
	auto invoke = [&](u32 a, u32 b, u32 c) {
		if constexpr (std::invocable<Func, u32, u32>)
			f(a, b);
		else
			f(a, b, c);
	};
	u32 partLen = size / partCount;
	u32 remainder = size - partLen * partCount;
	u32 begin = 0;
	u32 threadIndex = 0;
	for (u32 i = 0; i < remainder; i++) {
		invoke(begin, begin + partLen + 1, threadIndex++);
		begin += partLen + 1;
	}
	for (u32 i = 0; i < partCount - remainder; i++) {
		invoke(begin, begin + partLen, threadIndex++);
		begin += partLen;
	}
}
template <class Func>
    requires std::invocable<Func, u32, u32> ||
	         std::invocable<Func, u32, u32, u32>
void distributePartitionsAligned(u32 size, u32 partCount, u32 alignment, Func&& f) {
	u32 alignedPartCount = size / alignment;
	u32 remainder = size - alignedPartCount * alignment;

	distributePartitions(
	    alignedPartCount, partCount, [&](u32 begin, u32 end, u32 i) {
		    auto invoke = [&](u32 a, u32 b, u32 c) {
			    if constexpr (std::invocable<Func, u32, u32>)
				    f(a, b);
			    else
				    f(a, b, c);
		    };
		    invoke(begin * alignment,
			       end * alignment + remainder * (i + 1 == partCount),
			       i);
	    });
}

template <class Argument, tx::instantiation_of<TaskThread> Thread>
class TaskThreadDistributor {
public:
	TaskThreadDistributor() = default;
	TaskThreadDistributor(std::span<Thread> threads) : m_threads(threads) {}

	template <class... Func>
	    requires requires(Thread t, Argument arg) {
		    (t.template assign<Func>(arg), ...);
	    }
	void assign(std::convertible_to<Argument> auto... arg)
	    requires(sizeof...(arg) == sizeof...(Func))
	{
		(m_threads[m_index].template assign<Func>(std::move(arg)), ...);
		if (++m_index == m_threads.size()) m_index = 0;
	}

	void reset() { m_index = 0; }

private:
	std::span<Thread> m_threads;
	u32 m_index = 0;
};

// =============================================
// **************** Grid System ****************
// =============================================

// ################ Z Grid ################
/**
 * Using the ZGrid / Z-order curve to accomplish maximum cache locality when
 * accessing adjacent grids.
 * Forcing the grid side count to be pow2 for parallel update stability.
 */

/**
 * Some macro and instrinsic abomination have to be used here for direct access
 * of hardware instruction, and cross platform portability for machines that
 * don't have the instruction
 */
} // namespace tx

// ================ PDEP Adaptation Layer ================

#if defined(__BMI2__)
namespace tx {
constexpr bool PDEP_Available = true;
}
#define MACRO_PDEP_Available
#include <immintrin.h>
#else
namespace tx {
constexpr bool PDEP_Available = false;
}
#endif

namespace tx {
namespace intrin {
constexpr u32 pdep_u32(u32 x, u32 y) {
#ifdef MACRO_PDEP_Available
	return _pdep_u32(x, y);
#endif
	return 0;
}
constexpr u32 pext_u32(u32 x, u32 y) {
#ifdef MACRO_PDEP_Available
	return _pext_u32(x, y);
#endif
	return 0;
}
} // namespace intrin

// ================ Core Encoding/Decoding ================

inline constexpr u32 ZGridMaskX = 0x55555555; // 0101...
inline constexpr u32 ZGridMaskY = 0xAAAAAAAA; // 1010...

namespace impl {
constexpr u32 ZGridToComponentBit(u16 scalar) {
	u32 v = scalar;
	v = (v | (v << 8)) & 0x00FF00FF;
	v = (v | (v << 4)) & 0x0F0F0F0F;
	v = (v | (v << 2)) & 0x33333333;
	v = (v | (v << 1)) & 0x55555555;
	return v;
}
/// @param index ZGrid index
/// @return masked component
template <u32 Mask>
constexpr u32 ZGridIndexComponent(u32 index) {
	return index & Mask;
}
/// @param index ZGrid index
/// @param add masked component
/// @return masked component
template <u32 Mask>
constexpr u32 ZGridIndexComponentAdd(u32 index, u32 add) {
	return ((index | ~Mask) + add) & Mask;
}
/// @param index ZGrid index
/// @param sub masked component
/// @return masked component
template <u32 Mask>
constexpr u32 ZGridIndexComponentSub(u32 index, u32 sub) {
	return ((index & Mask) - sub) & Mask;
}
/// @param index ZGrid index
/// @param component masked component
/// @return ZGrid index
template <u32 Mask>
constexpr u32 ZGridIndexComponentApply(u32 index, u32 component) {
	return (index & ~Mask) | component;
}
} // namespace impl


// spread scalar to the deliated (encoded with 0 on the other axis) component
constexpr u32 ZGridToComponentX(u16 x) {
	if constexpr (PDEP_Available) {
		if !consteval { return intrin::pdep_u32(x, ZGridMaskX); }
	}
	return impl::ZGridToComponentBit(x);
}
// spread scalar to the deliated (encoded with 0 on the other axis) component
constexpr u32 ZGridToComponentY(u16 y) {
	if constexpr (PDEP_Available) {
		if !consteval { return intrin::pdep_u32(y, ZGridMaskY); }
	}
	return impl::ZGridToComponentBit(y) << 1;
}

constexpr u32 ZGridToIndex(uvec2 pos) {
	return ZGridToComponentX(pos.x) | ZGridToComponentY(pos.y);
}
constexpr uvec2 ZGridToPos(u32 index) {
	if constexpr (PDEP_Available)
		if !consteval { return { intrin::pext_u32(index, ZGridMaskX),
		                         intrin::pext_u32(index, ZGridMaskY) }; }
	auto compact = [](u32 v) -> u16 {
		v &= 0x55555555;
		v = (v ^ (v >> 1)) & 0x33333333;
		v = (v ^ (v >> 2)) & 0x0F0F0F0F;
		v = (v ^ (v >> 4)) & 0x00FF00FF;
		v = (v ^ (v >> 8)) & 0x0000FFFF;
		return static_cast<u16>(v);
	};
	return { compact(index), compact(index >> 1) };
}

// ================ Index Component Arithmetic ================
/**
 * The goal of index level arithmetic is to eliminate the index -> pos -> index
 * round trip when doing operation with an encoded ZGrid index, and instead
 * operate on the ZGrid index directly.
 */
/**
 * Note that ZGridIndexComponent*X/Y also works for isolated component wise
 * operation.
 * *There is one bit-op avoidable overhead for subtraction specifically, but it
 * is so negiligle that it's not even worth worrying.*
 */

[[nodiscard]] constexpr u32 ZGridIndexComponentX(u32 index) {
	return impl::ZGridIndexComponent<ZGridMaskX>(index);
}
[[nodiscard]] constexpr u32 ZGridIndexComponentY(u32 index) {
	return impl::ZGridIndexComponent<ZGridMaskY>(index);
}
[[nodiscard]] constexpr u32 ZGridIndexComponentAddX(u32 index, u32 val) {
	val = ZGridToComponentX(val); // auto spread for public api
	return impl::ZGridIndexComponentAdd<ZGridMaskX>(index, val);
}
[[nodiscard]] constexpr u32 ZGridIndexComponentAddY(u32 index, u32 val) {
	val = ZGridToComponentY(val); // auto spread for public api
	return impl::ZGridIndexComponentAdd<ZGridMaskY>(index, val);
}
[[nodiscard]] constexpr u32 ZGridIndexComponentSubX(u32 index, u32 val) {
	val = ZGridToComponentX(val); // auto spread for public api
	return impl::ZGridIndexComponentSub<ZGridMaskX>(index, val);
}
[[nodiscard]] constexpr u32 ZGridIndexComponentSubY(u32 index, u32 val) {
	val = ZGridToComponentY(val); // auto spread for public api
	return impl::ZGridIndexComponentSub<ZGridMaskY>(index, val);
}
[[nodiscard]] constexpr u32 ZGridIndexComponentApplyX(u32 index, u32 x) {
	return impl::ZGridIndexComponentApply<ZGridMaskX>(index, x);
}
[[nodiscard]] constexpr u32 ZGridIndexComponentApplyY(u32 index, u32 y) {
	return impl::ZGridIndexComponentApply<ZGridMaskY>(index, y);
}






// ################ PackedPartedView ################

// deliberately omited bound check
template <class T>
class PackedPartedView {
public:
	PackedPartedView() = default;
	PackedPartedView(T* data, const u32* meta, u32 metaSize)
	    : m_data(data), m_meta(meta), m_metaSize(metaSize) {}

	PackedPartedView(const PackedPartedView& other) = default;
	PackedPartedView& operator=(const PackedPartedView& other) = default;
	PackedPartedView(PackedPartedView&& other) = default;
	PackedPartedView& operator=(PackedPartedView&& other) = default;

public:
	using partition = std::span<T>;

	partition at(u32 partIndex) const {
		return at(partIndex, m_data, m_meta);
	}
	partition operator[](u32 partIndex) const { return at(partIndex); }

	T& at(u32 partIndex, u32 index) const {
		return at(partIndex, index, m_data, m_meta);
	}
	T& operator[](u32 partIndex, u32 index) const { return at(partIndex, index); }

	static partition at(u32 partIndex, T* data, const u32* meta) {
		return std::span<T>(data + *(meta + partIndex),
		                    data + *(meta + partIndex + 1));
	}
	static T& at(u32 partIndex, u32 index, T* data, const u32* meta) {
		return *(data + *(meta + partIndex) + index);
	}

	u32 size_partition() const { return m_metaSize - 1; }
	u32 size_element() const { return m_meta[m_metaSize - 1]; }

private:
	T* m_data = nullptr;
	const u32* m_meta = nullptr;
	u32 m_metaSize = 0;
};

class PackedPartedMetaView {
public:
	PackedPartedMetaView() = default;
	PackedPartedMetaView(const u32* meta, u32 metaSize)
	    : m_meta(meta), m_metaSize(metaSize) {}

	PackedPartedMetaView(const PackedPartedMetaView& other) = default;
	PackedPartedMetaView& operator=(const PackedPartedMetaView& other) = default;
	PackedPartedMetaView(PackedPartedMetaView&& other) = default;
	PackedPartedMetaView& operator=(PackedPartedMetaView&& other) = default;

public:
	u32 begin(u32 part) const { return m_meta[part]; }
	u32 end(u32 part) const { return m_meta[part + 1]; }
	u32 size(u32 part) const { return end(part) - begin(part); }
	bool empty(u32 part) const { return begin(part) == end(part); }

	static u32 begin(u32 part, const u32* meta) { return meta[part]; }
	static u32 end(u32 part, const u32* meta) { return meta[part + 1]; }
	static u32 size(u32 part, const u32* meta) { return end(part, meta) - begin(part, meta); }

	u32 size_partition() const { return m_metaSize - 1; }
	u32 size_element() const { return m_meta[m_metaSize - 1]; }

private:
	const u32* m_meta = nullptr;
	u32 m_metaSize = 0;
};

template <class Derived>
class ContainerViewingInterface {
	constexpr Derived& self() noexcept { return static_cast<Derived&>(*this); }
	constexpr const Derived& self() const noexcept { return static_cast<const Derived&>(*this); }

public:
	[[nodiscard]] constexpr bool empty() const noexcept {
		return self().begin() == self().end();
	}

	[[nodiscard]] constexpr auto size() const noexcept {
		return self().end() - self().begin();
	}

	[[nodiscard]] constexpr decltype(auto) front() { return *self().begin(); }
	[[nodiscard]] constexpr decltype(auto) front() const { return *self().begin(); }

	[[nodiscard]] constexpr decltype(auto) back() { return *(self().end() - 1); }
	[[nodiscard]] constexpr decltype(auto) back() const { return *(self().end() - 1); }

	template <class Index>
	constexpr decltype(auto) operator[](Index&& idx) {
		return self().begin()[std::forward<Index>(idx)];
	}

	template <class Index>
	constexpr decltype(auto) operator[](Index&& idx) const {
		return self().begin()[std::forward<Index>(idx)];
	}

	constexpr auto data() noexcept { return std::to_address(self().begin()); }
	constexpr auto data() const noexcept { return std::to_address(self().begin()); }
};

template <class T>
class AlternatingBufferOverlay
    : public ContainerViewingInterface<AlternatingBufferOverlay<T>> {
private:
	using View = UniformPartedView<T>;

public:
	struct Parameters {
		// the expected count of sub buffers the aggregate buffer will be
		// divided into
		u32 bufferCount = 2;
	};

	AlternatingBufferOverlay() = default;
	/// @param aggregateBufferPtr the aggregate buffer assigned to this overlay
	/// @param aggregateBufferSize the size of the provided buffer (in element)
	///
	/// If bufferSize / bufferCount is not an exact fit, the leftover memory
	/// will simply be discarded. Such case should be avoided.
	AlternatingBufferOverlay(
	    T* aggregateBufferPtr, u32 aggregateBufferSize, Parameters param = {})
	    : m_buffer(aggregateBufferPtr, aggregateBufferSize),
	      m_bufferSize(aggregateBufferSize / param.bufferCount),
	      m_bufferCount(param.bufferCount) {}
	AlternatingBufferOverlay(std::span<T> aggregateBuffer, Parameters param = {})
	    : AlternatingBufferOverlay(
	          aggregateBuffer.data(), static_cast<u32>(aggregateBuffer.size()),
	          param) {}

public:
	// ================ Public Interface ================

	static u32 findAggregateSize(u32 bufferSize, u32 bufferCount = 2) {
		return bufferSize * bufferCount;
	}

	template <class Self>
	std::span<tx::const_propagate<Self, T>> buffer(this Self&& self, i32 index = 0) {
		return View::at(impl::findSignedWrappedPhysIndex(
		                    self.m_index + index, (i32)self.m_bufferCount),
		                self.m_buffer.data, self.m_bufferSize);
	}
	template <class Self>
	std::span<tx::const_propagate<Self, T>> swap(this Self&& self) {
		self.m_index = (self.m_index + 1) % self.m_bufferCount;
		return self.buffer();
	}

	template <class Self>
	auto begin(this Self&& self) { return self.buffer().begin(); }
	template <class Self>
	auto end(this Self&& self) { return self.buffer().end(); }

private:
	tx::BasicSpan<T> m_buffer; // aggregate buffer
	i32 m_index = 0;
	u32 m_bufferSize = 0, m_bufferCount = 0; // sub buffer
};

// ################ Dynamic Memory Management ################

// spill buffer container. designed for case where majority of the requests
// are less than or equal expectedSize, while occasionally demand may spike
// Warning: do not use this if spike case happens often.
template <class T, tx::allocator Allocator = std::allocator<T>>
class SpillBufferOverlay {

public:
	SpillBufferOverlay(std::span<T> defaultBuffer,
	                   const Allocator& alloc = Allocator{})
	    : m_defaultBuffer(defaultBuffer), m_alloc(alloc) {}
	SpillBufferOverlay(T* defaultBufferPtr, u32 defaultBufferSize,
	                   const Allocator& alloc = Allocator{})
	    : SpillBufferOverlay(
	          std::span(defaultBufferPtr, defaultBufferSize), alloc) {}

	std::span<T> request(u32 size) {
		if (m_defaultBuffer.size() >= size) [[likely]] {
			if (m_alternativeBuffer) m_alternativeBuffer.reset();
			return m_defaultBuffer.subspan(0, size);
		} else if (m_alternativeBuffer && m_alternativeBuffer->size >= size) {
			return *m_alternativeBuffer;
		} else {
			if (m_alternativeBuffer) m_alternativeBuffer.reset();
			m_alternativeBuffer.emplace(size, m_alloc);
			return *m_alternativeBuffer;
		}
	}

	void clearCache() {
		if (m_alternativeBuffer) m_alternativeBuffer.reset();
	}

	std::span<T> use() {
		return m_alternativeBuffer ?
		           *m_alternativeBuffer :
		           m_defaultBuffer;
	}

private:
	std::span<T> m_defaultBuffer;
	std::optional<tx::BasicStorage<T, Allocator>> m_alternativeBuffer;
	[[no_unique_address]] Allocator m_alloc;
};

struct DynamicArenaOverlayConfig {
	// The threshold of size in bytes of which a free block will be
	// evicted (unlinked) from the free list to reduce allocation overhead
	// when it is under.
	u32 EvictionThreshold = 32;
};
// Designed targeting flexibility and convenience.
// The intended usage of this arena is to reuse dead buffer, part of a buffer
// or an already allocated memory, thus avoiding unnecessary allocation.
class DynamicArenaOverlay {
public:
	using Config = DynamicArenaOverlayConfig;

public:
	// ================ Construction ================

	DynamicArenaOverlay(void* data, u32 size, Config config = Config{})
	    : m_data(static_cast<u8*>(data)) { init_impl(size, config); }
	template <class T>
	DynamicArenaOverlay(std::span<T> buffer, Config config = Config{})
	    : DynamicArenaOverlay(buffer.data(),
		                      static_cast<u32>(buffer.size_bytes()),
		                      config) {}

	DynamicArenaOverlay(const DynamicArenaOverlay& other) = default;
	DynamicArenaOverlay& operator=(const DynamicArenaOverlay& other) = default;
	DynamicArenaOverlay(DynamicArenaOverlay&& other) = default;
	DynamicArenaOverlay& operator=(DynamicArenaOverlay&& other) = default;

public:
	// ================ Public Interface ================

	[[nodiscard]] u8* allocate(u32 size, u32 align = alignof(u32)) {
		impl::assert_impl(
		    [this, size] { return size <= availableSize(); },
		    [this, size] {
			    return std::format(
			        "Bad allocation. Size overflows buffer capacity. "
			        "size = {}; capacity = {}",
			        size, availableSize());
		    });
		impl::assert_impl(
		    [align] { return tx::isPowTwo(align); },
		    [align] {
			    return std::format(
			        "Bad allocation. Alignment is not power of 2. align = {}",
			        align);
		    });
		if (size == 0 || size > SizeMask) return nullptr;
		u32 allocSize = std::max(
		    tx::nextAlign(size, sizeof(u32)),
		    sizeof(FreeBlockMeta));
		align = std::max(align, static_cast<u32>(alignof(u32)));

		u32 blockOffset = seek_impl(allocSize, align);
		if (blockOffset == tx::InvalidU32) return nullptr;

		return reinterpret_cast<u8*>(
		    blockAt(freeBlockAlloc_impl(blockOffset, allocSize, align)) + 1);
	}

	void free(u8* ptr) {
		if (!ptr) return;
		u32 offset = static_cast<u32>(ptr - m_data) - sizeof(Block);
		impl::assert_impl(
		    [this, offset] { return offset < m_size() - sizeof(Block); },
		    [this, offset] {
			    return std::format(
			        "Bad free. Pointer out of range. ptr (offset) = {}; size = {}",
			        offset, m_size() - sizeof(Block));
		    });
		impl::assert_impl(
		    [offset] { return offset % sizeof(u32) == 0; },
		    [offset] { return std::format(
			               "Bad free. Pointer not aligned. offset = {}", offset); });
		impl::assert_impl([this, offset] { return !blockIsFree(offset); },
		                  [] { return "Bad free. Double free"; });
		blockFree_impl(offset);

		// merge
		u32 newOffset = freeBlockAttemptMergeFront_impl(offset);
		if (newOffset == offset) freeBlockLink_impl(offset);
		offset = newOffset;
		freeBlockAttemptMergeBack_impl(offset);

		// evict
		if (blockSize(offset) <= m_config().EvictionThreshold)
			freeBlockUnlink_impl(offset);
	}

public:
	// ================ Allocator ================

	template <class T>
	class Allocator;

	template <class T>
	Allocator<T> allocator();

	bool operator==(const DynamicArenaOverlay& other) {
		return other.m_data == this->m_data;
	}

private:
	// ================ Structures ================
	/**
	 * --- Buffer Description ---
	 * General:
	 * [ArenaHeader][SentinelBlock][AvailableBuffer]
	 *                             ^
	 *         AvailableBufferOffset
	 * 
	 * Initial:
	 * [ArenaHeader][SentinelBlock][FreeBlock]
	 * 
	 * Runtime (example):
	 * [ArenaHeader][SentinelBlock][FreeBlock][Block][Block][FreeBlock][Block]
	 * 
	 * Block:
	 * [Header][Payload]
	 * 
	 * Free Block:
	 * [Header][Payload]
	 *         [FreeMeta]
	 */

	/**
	 * All sizes stored are payload size, which does not include size of Block
	 * header.
	 * All offsets are offset to block header, relative to m_data.
	 */

	// block header
	struct Block {
		// default constructed block is not free
		u32 flag_size = SizeMask; // { bool free : 1; u32 size : 31; }
		u32 prevSize = tx::InvalidU32; // size of physically previous block
	};
	// free header
	struct FreeBlockMeta {
		// offset to previously freed block; having no previous means the free
		// block is the oldest freed block
		u32 prev = tx::InvalidU32;
		// offset to next freed block; having no next means the free block is
		// freed latest
		u32 next = tx::InvalidU32;
	};

	/**
	 * The free list is not ordered by physical position, but instead free
	 * sequence.
	 */

private:
	// ================ Data ================

	// m_data can be always assumed to be valid, since it is guarded at
	// construction and nothing changes it during runtime
	u8* m_data;

	// arena header
	// stores the meta data of the arena

	struct ArenaHeader {
		u32 size; // size of the entire buffer
		// free head; offset pointing to the last freed block in the chain
		u32 head;
		Config config;
	};

	static constexpr u32 AvailableBufferOffset = sizeof(ArenaHeader) + sizeof(Block);
	u32& m_size() const { return impl::at<ArenaHeader>(m_data)->size; }
	u32& m_head() const { return impl::at<ArenaHeader>(m_data)->head; }
	Config& m_config() const { return impl::at<ArenaHeader>(m_data)->config; }

private:
	// ================ Helpers ================

	Block* blockAt(u32 offset) const { return impl::at<Block>(m_data + offset); }
	FreeBlockMeta* freeBlockAt(u32 offset) {
		return impl::at<FreeBlockMeta>(m_data + offset + sizeof(Block));
	}

	// ---------------- Block Interpreter ----------------

	static constexpr u32 FreeMask = 1u << 31;
	static constexpr u32 SizeMask = ~FreeMask;

	bool blockIsFree(u32 offset) const { return (blockAt(offset)->flag_size & FreeMask) != 0; }
	void blockSetFree(u32 offset, bool free) {
		u32& flag_size = blockAt(offset)->flag_size;
		flag_size = (flag_size & SizeMask) | (static_cast<u32>(free) << 31);
	}
	u32 blockSize(u32 offset) const { return blockAt(offset)->flag_size & SizeMask; }
	void blockSetSize(u32 offset, u32 size) {
		u32& flag_size = blockAt(offset)->flag_size;
		flag_size = (flag_size & FreeMask) | (size & SizeMask);
	}

	u32 payloadBegin(u32 offset) const { return offset + sizeof(Block); }
	u32 payloadEnd(u32 offset) const { return offset + sizeof(Block) + blockSize(offset); }

	// ---------------- Arena Interpreter ----------------

	u32 availableSize() const {
		return m_size() - AvailableBufferOffset - sizeof(Block);
	}

private:
	// ================ Logic Implementation ================
	/**
	 * All allocation must be at least sizeof(FreeBlockMeta).
	 */

	void init_impl(u32 size, Config config) {
		// null guard
		if (!m_data) throw std::runtime_error(
			"Bad construction. Invalid pointer provided.");

		// promote to sizeof(FreeBlockMeta) to prevent eviction currupting data
		config.EvictionThreshold = std::max(
		    config.EvictionThreshold, static_cast<u32>(sizeof(FreeBlockMeta)));
		// truncate to align to sizeof(u32)
		size = (size & ~(sizeof(u32) - 1));
		// tiny buffer guard
		if (size < sizeof(ArenaHeader) + sizeof(Block) * 2 + sizeof(FreeBlockMeta))
			throw std::runtime_error(
			    std::format(
			        "Bad construction. Insufficient buffer size provided. "
			        "size = {}; minimumSize = {}",
			        size, sizeof(ArenaHeader) + sizeof(Block) + sizeof(FreeBlockMeta)));

		// init header
		ArenaHeader* header = impl::construct<ArenaHeader>(m_data);
		header->size = size;
		header->head = AvailableBufferOffset;
		header->config = config;

		// init sentinel
		blockConstruct_impl(AvailableBufferOffset - sizeof(Block));
		blockSetSize(AvailableBufferOffset - sizeof(Block), 0);

		// init start up state
		// the entire buffer is just a big free block
		blockConstruct_impl(AvailableBufferOffset);
		blockSetSize(AvailableBufferOffset, availableSize());
		blockAt(AvailableBufferOffset)->prevSize = 0;
		blockFree_impl(AvailableBufferOffset);
	}

	// ---------------- Allocate ----------------

	u32 findFreeBlockAllocOffset_impl(u32 offset, u32 size, u32 align) {
		return static_cast<u32>(
		    tx::lastAlign(m_data + payloadEnd(offset) - size, align) - m_data);
	}

	// seek for a vacancy in the arena for an allocation
	/// @return block offset; InvalidU32 is not found
	/// @param size allocation size, exclude block header
	u32 seek_impl(u32 size, u32 align) {
		u32 head = m_head();
		while (head != tx::InvalidU32) {
			if (u32 allocOffset = findFreeBlockAllocOffset_impl(head, size, align);
			    allocOffset >= payloadBegin(head) &&
			    allocOffset < m_size()) return head;
			head = freeBlockAt(head)->next;
		}
		return tx::InvalidU32;
	}

	/// @param offset offset of free block
	/// @param size target block size, exclude block header
	/// @return offset of the block allocated
	u32 freeBlockAlloc_impl(u32 offset, u32 size, u32 align) {
		u32 payloadOffset = findFreeBlockAllocOffset_impl(offset, size, align);
		u32 payloadSize = payloadEnd(offset) - payloadOffset;
		u32 allocOffset = payloadOffset - sizeof(Block);
		u32 remainedSize = allocOffset - offset; // raw size, includes block header

		if (remainedSize <= m_config().EvictionThreshold + sizeof(Block)) {
			// the remaining size is not sufficient to stay in the chain; evict
			// or edge case of size overflows meta but fits in pure capacity
			// allocate the entire block and delete the free block

			// since alignment is in consideration, we cannot just return the
			// block itself, since doing so it will be unaligned.
			// solution: return the aligned allocation offset, and increase the
			// size of the previous block for the contiguous block invariant.

			u32 prevSize = blockAt(offset)->prevSize;

			freeBlockUnlink_impl(offset);
			blockConstruct_impl(allocOffset);
			blockSetSize(allocOffset, payloadSize);
			blockUpdatePrevSize_impl(allocOffset);

			if (remainedSize <= sizeof(FreeBlockMeta) + sizeof(Block)) {
				// too small to even fit meta data; total destruction; merge
				// into prev block

				// prevSize being tx::InvalidU32 (block is first) case is
				// eliminated by the permanent allocated sentinal at the front
				u32 prev = offset - prevSize - sizeof(Block);
				blockSetSize(prev, blockSize(prev) + remainedSize);
				blockUpdatePrevSize_impl(prev);
			} else {
				// eviction
				blockSetSize(offset, remainedSize - sizeof(Block));
				blockUpdatePrevSize_impl(offset);
			}

			return allocOffset;
		}

		blockConstruct_impl(allocOffset);

		blockSetSize(allocOffset, payloadSize);
		blockUpdatePrevSize_impl(allocOffset);
		blockSetSize(offset, remainedSize - sizeof(Block));
		blockUpdatePrevSize_impl(offset);
		return allocOffset;
	}

	Block* blockConstruct_impl(u32 offset) {
		return impl::construct<Block>(m_data + offset);
	}

	// update prev size of the back block of a block
	void blockUpdatePrevSize_impl(u32 offset) {
		u32 nextBlockOffset = payloadEnd(offset);
		if (nextBlockOffset < m_size())
			blockAt(nextBlockOffset)->prevSize = blockSize(offset);
	}


	// ---------------- Free ----------------

	FreeBlockMeta* blockFree_impl(u32 offset) {
		Block* block = blockAt(offset);
		block->flag_size |= FreeMask;
		return impl::construct<FreeBlockMeta>(
		    m_data + offset + sizeof(Block));
	}

	// append a free block to the chain
	void freeBlockLink_impl(u32 offset) {
		freeBlockAt(offset)->next = m_head();
		if (m_head() != tx::InvalidU32)
			freeBlockAt(m_head())->prev = offset;
		m_head() = offset;
	}
	// delete a free block from the chain
	void freeBlockUnlink_impl(u32 offset) {
		FreeBlockMeta* meta = freeBlockAt(offset);
		if (meta->prev == tx::InvalidU32)
			m_head() = meta->next;
		else
			freeBlockAt(meta->prev)->next = meta->next;
		if (meta->next != tx::InvalidU32)
			freeBlockAt(meta->next)->prev = meta->prev;
		meta->next = tx::InvalidU32;
		meta->prev = tx::InvalidU32;

		/**
		 * Sentinal Invariant: Since prev and next cannot be the same block,
		 * if a block has next == prev, it is an unlinked block.
		 */
	}
	bool freeBlockLinked_impl(u32 offset) {
		return (freeBlockAt(offset)->next != freeBlockAt(offset)->prev) ||
		       (m_head() == offset);
	}

	// offset must be a unlinked block
	/// @return offset of the new block; original offset if failed
	u32 freeBlockAttemptMergeFront_impl(u32 offset) {
		// guard no front block (removed because the sentinel block)
		// if (blockAt(offset)->prevSize == tx::InvalidU32) return offset;
		u32 other = offset - blockAt(offset)->prevSize - sizeof(Block);
		// guard non-free block
		if (!blockIsFree(other)) return offset;
		if (!freeBlockLinked_impl(other))
			freeBlockLink_impl(other);
		freeBlockMerge_impl(other, offset);
		return other;
	}
	// offset must be a linked block
	bool freeBlockAttemptMergeBack_impl(u32 offset) {
		u32 other = payloadEnd(offset);
		// guard no back block; guard non-free block
		if (other >= m_size() || !blockIsFree(other)) return false;
		if (freeBlockLinked_impl(other)) freeBlockUnlink_impl(other);
		freeBlockMerge_impl(offset, other);
		return true;
	}

	// block of offseta must be immediately before block offsetb
	// block offseta must be linked while offsetb is unlinked
	// both block must be free
	void freeBlockMerge_impl(u32 offseta, u32 offsetb) {
		blockSetSize(offseta, blockSize(offseta) + blockSize(offsetb) + sizeof(Block));
		blockUpdatePrevSize_impl(offseta);
	}
};

template <class T>
class DynamicArenaOverlay::Allocator {
public:
	// ================ Lifetime ================

	Allocator(DynamicArenaOverlay arena) : m_arena(arena) {}

	Allocator(const Allocator& other) = default;
	Allocator& operator=(const Allocator& other) = default;
	Allocator(Allocator&& other) = default;
	Allocator& operator=(Allocator&& other) = default;

	template <typename U>
	friend class Allocator;
	template <class U>
	Allocator(Allocator<U> other) : m_arena(other.m_arena) {}

public:
	// ================ Allocator Public Interface ================

	using value_type = T;

	[[nodiscard]] T* allocate(size_t n) {
		u8* ptr = m_arena.allocate(n * sizeof(T), alignof(T));
		if (!ptr) throw std::bad_alloc();
		return reinterpret_cast<T*>(ptr);
	}

	void deallocate(T* ptr, size_t) {
		m_arena.free(reinterpret_cast<u8*>(ptr));
	}

	template <class U>
	bool operator==(const Allocator<U>& other) const { return other.m_arena == this->m_arena; }

private:
	// storing arena object instead of arena ptr because by design all state of
	// the arena are in the buffer, the object is only a ptr to the buffer
	DynamicArenaOverlay m_arena;
};

template <class T>
DynamicArenaOverlay::Allocator<T> DynamicArenaOverlay::allocator() {
	return Allocator<T>(*this);
}

// ################ State Memory Management ################

// Init time allocation planner
// Designed targeting flexibility, convenience and efficiency.
// The intended usage of this arena is to bulk initialize large-scale,
// persistent allocation of a system at startup.
// The purpose of this arena is to make the memory usage of the system
// continuous.
// It is NOT designed for dynamic allocation.
class StaticArena {
	/**
	 * There are 2 stages to the usage of StaticArena:
	 * - Initialization
	 * - Runtime
	 * In which the logic of StaticArena only serves the former. During runtime
	 * when all allocation are claimed, the StaticArena object should not be
	 * interacted with. It is only kept as member of a class for RAII memory
	 * managing.
	 * 
	 * The initialization of StaticArena consist of 2 phases:
	 * - Specify
	 *   Describe the meta of each allocation.
	 * - Claim
	 *   After actual memory allocation, claim the actual pointer of each
	 *   allocation
	 * Note that these stages are inter connected only with the sequence of
	 * allocation. Which means the sequence of claiming the allocations must
	 * match the sequence of specifying them.
	 */

private:
	// ================ Specification ================
	/**
 	 * Accumulate the allocation description for aggregate allocation.
 	 */

	struct Allocation {
		u32 size = 0;
		u32 align = 1;
	};

public:
	class Specifyer {
		friend class StaticArena;

	public:
		Specifyer() = default;
		Specifyer(const Specifyer& other) = delete;
		Specifyer& operator=(const Specifyer& other) = delete;
		Specifyer(Specifyer&& other) = default;
		Specifyer& operator=(Specifyer&& other) = default;

	public:
		void allocate(u32 size, u32 align = alignof(u32)) {
			m_registry.push_back(Allocation{ size, align });
			m_meta.size = tx::nextAlign(m_meta.size, align) + size;
			m_meta.align = std::max(m_meta.align, align);
		}
		template <class T>
		void allocate(u32 count, u32 align = alignof(T)) {
			if (align < alignof(T)) throw std::runtime_error(
				"StaticArena::Specifyer: Bad alloc. "
				"Align provided underflow type alignment.");
			allocate(count * sizeof(T), align);
		}

	private:
		std::vector<Allocation> m_registry;
		struct Meta_impl {
			u32 size = 0;
			u32 align = 1; // max align
		} m_meta;
	};

public:
	// ================ Claim ================

	template <tx::allocator Allocator = std::allocator<u8>>
	class Claimer {
		friend class StaticArena;

	private:
		using alloc_traits = tx::typed_allocator_traits<Allocator, u8>;
		[[no_unique_address]] Allocator m_allocator;

	public:
		Claimer(Specifyer&& spec, Allocator alloc = Allocator{})
		    : m_allocator(std::move(alloc)),
		      m_buffer(alloc_traits::allocate(
		                   m_allocator, spec.m_meta.size + spec.m_meta.align),
			           spec.m_meta.size + spec.m_meta.align),
		      m_registry(std::move(spec.m_registry)),
		      m_state(0, tx::nextAlign(m_buffer.data, spec.m_meta.align)) {}
		template <std::invocable<Specifyer&> Func>
		Claimer(Func&& f, Allocator alloc = Allocator{})
		    : Claimer([&] {
			      Specifyer spec;
			      f(spec);
			      return spec;
		      }(),
			          std::move(alloc)) {}
		~Claimer() {
			if (m_buffer.data) alloc_traits::deallocate(
				m_allocator, m_buffer.data, m_buffer.size);
		}

		Claimer(const Claimer& other) = delete;
		Claimer& operator=(const Claimer& other) = delete;

		Claimer(Claimer&& other)
		    : m_allocator(std::move(other.m_allocator)),
		      m_buffer(std::exchange(other.m_buffer, {})),
		      m_registry(std::move(other.m_registry)),
		      m_state(std::exchange(other.m_state, {})) {}
		Claimer& operator=(Claimer&& other) {
			if (this == &other) return *this;
			if (m_buffer.data) alloc_traits::deallocate(
				m_allocator, m_buffer.data, m_buffer.size);

			m_allocator = std::move(other.m_allocator);
			m_buffer = std::exchange(other.m_buffer, {});
			m_registry = std::move(other.m_registry);
			m_state = std::exchange(other.m_state, {});

			return *this;
		}


	public:
		// ================ Public Interface ================

		// claiming is completely sequence dependent
		// the sequence of claiming must match the sequence of allocating
		void* claim() {
			if (exhausted()) throw std::runtime_error(
				"StaticArena::Claimer: Bad claim. "
				"Attempting to claimed more allocations than specified.");
			auto [size, align] = m_registry[m_state.allocIndex++];
			m_state.allocHead = tx::nextAlign(m_state.allocHead, align);
			void* ret = static_cast<void*>(m_state.allocHead);
			m_state.allocHead += size;
			return ret;
		}
		u32 querySize() {
			if (exhausted()) throw std::runtime_error(
				"StaticArena::Claimer: Bad claim. "
				"Attempting to claimed more allocations than specified.");
			auto [size, align] = m_registry[m_state.allocIndex];
			return size;
		}
		template <class T>
		std::span<T> claim() {
			u32 size = querySize() * sizeof(T);
			return std::span(static_cast<T*>(claim()), size);
		}

		bool exhausted() const { return m_registry.size() == m_state.allocIndex; }

	private:
		tx::BasicSpan<u8> m_buffer;
		std::vector<Allocation> m_registry;
		struct State_impl {
			u32 allocIndex = 0;
			u8* allocHead = nullptr;
		} m_state;
	};

public:
	/**
	 * The StaticArena object itself shall be a persistent member through out
	 * the lifetime of the parent. However, it is only for RAII memory
	 * management, and should not be interacted with during runtime.
	 * All pointers should be already acquired during the Claim phase.
	 * 
	 * When constructing a StaticArena object, all allocations in Claimer must
	 * be already claimed.
	 * The Claimer will be nulled after construction of the StaticArena. It
	 * shall be destoryed immediately after.
	 */
	template <tx::allocator Allocator = std::allocator<u8>>
	StaticArena(Claimer<Allocator>&& claimer)
	    : m_freer([&] {
		      if (!claimer.exhausted()) throw std::runtime_error(
			      "StaticArena: Bad construction. Claimer not exhausted.");
		      return [alloc = std::move(claimer.m_allocator),
			          buffer = claimer.m_buffer] {
			      Claimer<Allocator>::alloc_traits::deallocate(
			          alloc, buffer.data, buffer.size);
		      };
	      }()) { claimer.m_buffer.data = nullptr; }
	template <tx::allocator Allocator,
	          std::invocable<Specifyer&> SpecifyFunc,
	          std::invocable<Claimer<Allocator>&> ClaimFunc>
	StaticArena(SpecifyFunc&& sf, ClaimFunc&& cf, Allocator alloc = Allocator{})
	    : StaticArena([&] {
		      Claimer<Allocator> claimer(std::forward<SpecifyFunc>(sf), alloc);
		      cf(claimer);
		      return claimer;
	      }()) {}
	// std::allocator overload
	template <std::invocable<Specifyer&> SpecifyFunc,
	          std::invocable<Claimer<std::allocator<u8>>&> ClaimFunc>
	StaticArena(SpecifyFunc&& sf, ClaimFunc&& cf)
	    : StaticArena([&] {
		      Claimer<std::allocator<u8>> claimer(
		          std::forward<SpecifyFunc>(sf), std::allocator<u8>{});
		      cf(claimer);
		      return claimer;
	      }()) {}
	~StaticArena() {
		if (m_freer) m_freer();
	}

	StaticArena(const StaticArena& other) = delete;
	StaticArena& operator=(const StaticArena& other) = delete;
	StaticArena(StaticArena&& other)
	    : m_freer(std::move(other.m_freer)) { other.m_freer = nullptr; }
	StaticArena& operator=(StaticArena&& other) {
		if (m_freer) m_freer();
		m_freer = std::move(other.m_freer);
		other.m_freer = nullptr;
		return *this;
	}

private:
	std::function<void()> m_freer;
};

/**
 * WARNING: The pointers supplied to the generator must not be relocated before
 * generate being called.
 */
class StaticArenaGenerator {
public:
	// ================ Public Interface ================

	/// @param callback will be called after memory is allocated and claimed
	void allocate(u32 size, std::function<void(void*, u32)> callback = tx::Nothing{},
	              u32 align = 1) {
		m_spec.allocate(size, align);
		m_cbs.push_back(callback);
	}
	template <class T>
	void allocate(u32 count, std::function<void(T*, u32)> callback = tx::Nothing{},
	              u32 align = alignof(T)) {
		m_spec.allocate<T>(count, align);
		m_cbs.push_back([cb = std::move(callback)](void* ptr, u32 size) {
			cb(static_cast<T*>(ptr), size / sizeof(T));
		});
	}

public:
	template <tx::allocator Allocator = std::allocator<u8>>
	static StaticArena generate(StaticArenaGenerator&& generator,
	                            Allocator alloc = Allocator{}) {
		return generator.generate_impl(std::move(alloc));
	}
	template <std::invocable<StaticArenaGenerator&> Func,
	          tx::allocator Allocator = std::allocator<u8>>
	static StaticArena generate(Func&& f, Allocator alloc = Allocator{}) {
		StaticArenaGenerator generator;
		f(generator);
		return generate(std::move(generator), std::move(alloc));
	}

private:
	StaticArena::Specifyer m_spec;
	std::vector<std::function<void(void*, u32)>> m_cbs;

private:
	template <tx::allocator Allocator>
	StaticArena generate_impl(Allocator&& alloc) {
		return StaticArena(
		    [this](StaticArena::Specifyer& spec) { spec = std::move(m_spec); },
		    [this](StaticArena::Claimer<Allocator>& claimer) {
			    for (u32 i = 0; i < m_cbs.size(); i++) {
				    u32 size = claimer.querySize();
				    m_cbs[i](claimer.claim(), size);
			    }
		    },
		    std::move(alloc));
	}
};

template <class T>
struct StaticArenaStorage {
	using value_type = T;

	StaticArenaStorage(u32 size, StaticArenaGenerator& generator) {
		generator.allocate<T>(size, [this](T* ptr, u32 size_) {
			this->data = ptr;
			this->size = size_;
		});
	}
	StaticArenaStorage() = default;

	StaticArenaStorage(const StaticArenaStorage& other) = delete;
	StaticArenaStorage& operator=(const StaticArenaStorage& other) = delete;
	StaticArenaStorage(StaticArenaStorage&& other) = delete;
	StaticArenaStorage& operator=(StaticArenaStorage&& other) = delete;

	static StaticArenaStorage move(StaticArenaStorage&& other) {
		return StaticArenaStorage{ std::exchange(other.data, nullptr),
		                           std::exchange(other.size, 0) };
	}

	operator std::span<T>() const { return std::span<T>(data, data + size); }

	T* data = nullptr;
	u32 size = 0;

private:
	StaticArenaStorage(T* d, u32 s) : data(d), size(s) {}
};

/**
 * DevNote: Proposal: Use `typename C::value_type` instead of template template
 */

template <class T, template <class...> class Container>
    requires(std::constructible_from<Container<T>, T*, u32> &&
	         std::is_move_assignable_v<Container<T>>)
struct StaticArenaConstructBasicContainer {
	Container<T>* container;
	StaticArenaConstructBasicContainer(Container<T>& container_)
	    : container(&container_) {}
	void operator()(T* ptr, u32 size) {
		*container = Container<T>(ptr, size);
	}
};

template <class T, template <class...> class Container>
    requires(requires { typename Container<T>::Parameters; } &&
	         std::constructible_from<
                 Container<T>, T*, u32, typename Container<T>::Parameters> &&
	         std::is_move_assignable_v<Container<T>>)
struct StaticArenaConstructParameterizedContainer {
	Container<T>* container;
	typename Container<T>::Parameters param;
	StaticArenaConstructParameterizedContainer(
	    Container<T>& container_, typename Container<T>::Parameters param_)
	    : container(&container_), param(param_) {}
	void operator()(T* ptr, u32 size) {
		*container = Container<T>(ptr, size, std::move(param));
	}
};

// ################ Camera System ################

struct CameraControllerConfig {
	f32 velocity = 0.05f;
	f32 zoomFactor = 0.9f; // for zoom out
};

class CameraController {
public:
	CameraController(GLFWwindow* window, CameraControllerConfig config_ = CameraControllerConfig{})
	    : config(config_) {
		glfwSetScrollCallback(window, [](GLFWwindow*, double, double yoffset) {
			CameraController::glfwScollReport += yoffset;
		});
		glfwSetFramebufferSizeCallback(window, [](GLFWwindow*, int width, int height) {
			gl::viewPort(0, 0, width, height);
			CameraController::glfwWindowDimension = uvec2(width, height);
		});
	}

	// Func will be invoked with the new camera data if there are any changes
	// pos, viewportScale, zoom
	template <std::invocable<vec2, vec2, f32> Func>
	void update(GLFWwindow* window, Func&& f) {
		updateViewport_impl();
		updateMovement_impl(window);
		updateZoom_impl(window);
		if (m_state.diff) f(m_data.pos * m_data.zoom, m_data.viewportScale, m_data.zoom);
		m_state.diff = false;
	}

public:
	CameraControllerConfig config;

private:
	inline static f32 glfwScollReport = 0.0f;
	inline static uvec2 glfwWindowDimension =
	    uvec2{ tx::InvalidU32, tx::InvalidU32 };

private:
	struct {
		// position are always in world coordinates
		vec2 pos = tx::Origin;
		vec2 viewportScale = vec2{ 1.0f, 1.0f };
		f32 zoom = 1.0f;
	} m_data;

	struct {
		vec2 dragLastPos;
		uvec2 lastWindowDimension = uvec2{ tx::InvalidU32, tx::InvalidU32 };
		bool isDragging = false;
		bool diff = false;
	} m_state;

private:
	// ================ Helpers ================

	// find NDC on screen from mouse position
	vec2 normalizeMousePos_impl(uvec2 pos) {
		return vec2((pos.x - m_state.lastWindowDimension.x * 0.5f) /
		                (m_state.lastWindowDimension.x * 0.5f),
		            -(pos.y - m_state.lastWindowDimension.y * 0.5f) /
		                (m_state.lastWindowDimension.y * 0.5f));
	}
	// find world coordinate from screen NDC
	vec2 findWorldCoordinate_impl(vec2 pos) {
		return m_data.pos + pos / (m_data.zoom * m_data.viewportScale);
	}

private:
	void updateMovement_impl(GLFWwindow* window) {
		if (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS) {
			m_state.diff = true;
			m_data.pos.y += config.velocity / m_data.zoom;
		}
		if (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS) {
			m_state.diff = true;
			m_data.pos.y -= config.velocity / m_data.zoom;
		}
		if (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS) {
			m_state.diff = true;
			m_data.pos.x += config.velocity / m_data.zoom;
		}
		if (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS) {
			m_state.diff = true;
			m_data.pos.x -= config.velocity / m_data.zoom;
		}
		if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_MIDDLE) ||
		    glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT)) {
			m_state.diff = true;

			vec2 mousePos = findWorldCoordinate_impl(
			    normalizeMousePos_impl(tx::glfwGetCursorPos(window)));

			if (m_state.isDragging) {
				vec2 delta = mousePos - m_state.dragLastPos;
				m_data.pos -= delta;
				m_state.dragLastPos = mousePos - delta;
			} else {
				m_state.dragLastPos = mousePos;
			}

			m_state.isDragging = true;
		} else {
			m_state.isDragging = false;
		}
	}

	void zoom_impl(f32 zoomFactor, vec2 anchor) {
		m_data.zoom *= zoomFactor;
		m_data.pos = anchor + (m_data.pos - anchor) / zoomFactor;
	}
	void updateZoom_impl(GLFWwindow* window) {
		if (glfwScollReport == 0.0f) return;
		m_state.diff = true;

		f32 zoomFactor = tx::powi(
		    glfwScollReport < 0 ? config.zoomFactor : 1 / config.zoomFactor,
		    static_cast<u32>(std::abs(glfwScollReport)));
		zoom_impl(zoomFactor,
		          findWorldCoordinate_impl(
		              normalizeMousePos_impl(
		                  tx::glfwGetCursorPos(window))));

		glfwScollReport = 0.0f;
	}
	void updateViewport_impl() {
		if (glfwWindowDimension == m_state.lastWindowDimension) return;
		m_state.diff = true;

		// normalized dimension scale
		m_data.viewportScale = vec2(
		    std::min(glfwWindowDimension.x, glfwWindowDimension.y) /
		        static_cast<f32>(glfwWindowDimension.x),
		    std::min(glfwWindowDimension.x, glfwWindowDimension.y) /
		        static_cast<f32>(glfwWindowDimension.y));

		m_state.lastWindowDimension = glfwWindowDimension;
	}
};


template <std::invocable<std::string_view> Func =
              decltype([](std::string_view str) { std::cout << str << '\n'; })>
inline void checkHardwareSupport(Func&& f = Func{}) {
	if constexpr (!PDEP_Available)
		f("[Warning]: Target machine missing Bit Manipulation Instruction Set 2 "
		  "(BMI2) support. Some features or optimizations might be unavailable.");
}
} // namespace tx