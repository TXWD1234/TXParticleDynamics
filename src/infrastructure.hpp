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
#include <memory>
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
	{
		(m_queue.push(Task{ Func{}, std::move(arg) }), ...);
	}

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
		if (++m_index == m_threads.size())
			m_index = 0;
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
inline u32 pdep_u32(u32 x, u32 y) {
#ifdef MACRO_PDEP_Available
	return _pdep_u32(x, y);
#endif
	return 0;
}
inline u32 pext_u32(u32 x, u32 y) {
#ifdef MACRO_PDEP_Available
	return _pext_u32(x, y);
#endif
	return 0;
}
} // namespace intrin

inline u32 ZGridToIndex(uvec2 pos) {
	if constexpr (PDEP_Available)
		return intrin::pdep_u32(pos.x, 0x55555555) |
		       intrin::pdep_u32(pos.y, 0xAAAAAAAA);
	else {
		auto spread = [](u16 val) -> u32 {
			u32 v = val;
			v = (v | (v << 8)) & 0x00FF00FF;
			v = (v | (v << 4)) & 0x0F0F0F0F;
			v = (v | (v << 2)) & 0x33333333;
			v = (v | (v << 1)) & 0x55555555;
			return v;
		};
		return spread(pos.x) | (spread(pos.y) << 1);
	}
}
inline uvec2 ZGridToPos(u32 index) {
	if constexpr (PDEP_Available)
		return { intrin::pext_u32(index, 0x55555555),
		         intrin::pext_u32(index, 0xAAAAAAAA) };
	else {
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
} // namespace tx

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

template <class T, tx::allocator Allocator = std::allocator<T>>
class AlternatingBuffer
    : public ContainerViewingInterface<AlternatingBuffer<T, Allocator>> {
private:
	using View = UniformPartedView<T>;

public:
	AlternatingBuffer() = default;
	AlternatingBuffer(u32 bufferSize, u32 bufferCount = 2,
	                  Allocator alloc = Allocator{})
	    : m_data(bufferSize * bufferCount, alloc),
	      m_bufferSize(bufferSize), m_bufferCount(bufferCount) {
	}

	template <class Self>
	std::span<tx::const_propagate<Self, T>> buffer(this Self&& self, i32 index = 0) {
		return View::at(impl::findSignedWrappedPhysIndex(
		                    self.m_index + index, (i32)self.m_bufferCount),
		                self.m_data.data, self.m_bufferSize);
	}
	void swap() {
		m_index = (m_index + 1) % m_bufferCount;
	}

	template <class Self>
	auto begin(this Self&& self) { return self.buffer().begin(); }
	template <class Self>
	auto end(this Self&& self) { return self.buffer().end(); }

private:
	tx::BasicStorage<T, Allocator> m_data;
	i32 m_index = 0;
	u32 m_bufferSize = 0, m_bufferCount = 0;
};

// ################ Dynamic Memory Management ################

// spill buffer container. designed for case where majority of the requests
// are less than or equal expectedSize, while occasionally demand may spike
// Warning: do not use this if spike case happens often.
template <class T, tx::allocator Allocator = std::allocator<T>>
class SpillBuffer {

public:
	SpillBuffer(u32 expectedSize, const Allocator& alloc = Allocator{})
	    : m_cache(expectedSize, alloc) {}

	template <std::invocable<T*> Func>
	void request(u32 size, Func&& f) {
		if (m_cache.size >= size) [[likely]]
			f(m_cache.data);
		else {
			tx::BasicStorage<T, Allocator> tempStorage(size, m_cache.allocator);
			f(tempStorage.data);
		}
	}

private:
	tx::BasicStorage<T, Allocator> m_cache;
};

// Designed targeting flexibility and convenience.
// The intended usage of this arena is to reuse dead buffer, part of a buffer
// or an already allocated memory, thus avoiding unnecessary allocation.
class DynamicArenaOverlay {
public:
	DynamicArenaOverlay() {}

public:
	// ================ Public Interface ================

	u8* allocate(u32 size) {
		u32 allocSize = tx::nextAlign(size, sizeof(u32)) + sizeof(Allocation);
		allocSize = std::max(allocSize, static_cast<u32>(sizeof(Block)));

		u32 blockOffset = seek_impl(allocSize);
		if (blockOffset == 0) {
			blockConstructFront_impl();
			blockOffset = 1;
		} else if (blockOffset == InvalidU32)
			return nullptr;

		return reinterpret_cast<u8*>(
		    allocConstruct_impl(blockOffset, allocSize) + 1);
	}

	void free(u8* ptr) {
		u32 offset = static_cast<u32>(ptr - m_data) - sizeof(Allocation);
		Allocation* alloc = allocAt(offset);
		Block* parent = blockAt(alloc->block);

		// last allocation edge case
		if (alloc->next == tx::InvalidU32) {
			u32 size = parent->end() - offset;
			parent->size -= size;
			if (parent->size != 0)
				// since after removing the size of the target allocation the
				// size is still bigger then zero, at least one more allocation
				// exists in this block
				blockSecondLastAlloc_impl(alloc->block)->next = tx::InvalidU32;
			return;
		}

		u32 size = alloc->next - offset;
		u32 parentFirstAllocOffset = parent->offset + sizeof(Block);
		u32 parentNewSize = offset - (parentFirstAllocOffset);
		u32 blockOffset = alloc->next - sizeof(Block);
		Block* block = blockConstruct_impl(blockOffset);
		block->next = parent->next;
		block->size = parent->size - parentNewSize - size;
		/**
		 * Since in this context there is no information about the previous
		 * block, we cannot remove empty block (parent) here directly.
		 */

		if (offset != parentFirstAllocOffset) {
			// update next ptr of previous allocation
			Allocation* curr = allocAt(parentFirstAllocOffset);
			while (curr->next != offset) {
				curr = allocAt(curr->next);
			}
		}

		// update all following allocs to new block
		Allocation* curr = allocAt(alloc->next);
		curr->block = blockOffset;
		while (curr->next != tx::InvalidU32) {
			curr = allocAt(curr->next);
			curr->block = blockOffset;
		}

		parent->next = blockOffset;
		parent->size = parentNewSize;
	}

private:
	// ================ Data ================

	u8* m_data;
	u32 m_size;

	u32 m_head = tx::InvalidU32;

	struct Block : public tx::IndexRange {
		//u32 prev = tx::InvalidU32; // previous block offset
		u32 next = tx::InvalidU32; // next block offset

		u32 end() const { return tx::IndexRange::end() + sizeof(Block); }
	};
	struct Allocation {
		u32 block = tx::InvalidU32; // parent block offset
		u32 next = tx::InvalidU32;
	};

private:
	// ================ Helpers ================

	Block* blockAt(u32 offset) { return impl::at<Block>(m_data + offset); }
	Allocation* allocAt(u32 offset) { return impl::at<Allocation>(m_data + offset); }

private:
	// ================ Logic ================
	/**
	 * offset 0 is reserved as sentinal. allocation start at offset 1.
	 */

	// seek for a vacancy in the arena for an allocation
	// also has side effect of removing any stale 0 sized blocks
	// effectively a scan update
	/// @return block offset; 0 is front; InvalidU32 is not found
	/// @param size allocation size, include alloc header
	u32 seek_impl(u32 size) {
		if (m_head == tx::InvalidU32) return 0;
		Block* curr = blockAt(m_head);
		if (curr->offset >= size + sizeof(Block)) return 0;

		while (curr->next != tx::InvalidU32) {
			Block* next = blockAt(curr->next);
			if (next->size == 0) {
				blockRemove_impl(next, curr);
				continue;
			}
			u32 diff = next->begin() - curr->end();
			if (diff >= size) return curr->offset;
			curr = next;
		}
		// at the end of all blocks
		if (curr->end() + size <= m_size) return curr->offset;
		return tx::InvalidU32;
	}
	void blockRemove_impl(Block* target, Block* prev) {
		prev->next = target->next;
	}

	Block* blockConstruct_impl(u32 offset) {
		return std::construct_at(reinterpret_cast<Block*>(m_data + offset),
		                         IndexRange{ offset, 0 }, tx::InvalidU32);
	}
	Block* blockConstructFront_impl() {
		Block* block = blockConstruct_impl(1);
		block->next = m_head;
		m_head = 1;
		return block;
	}

	Allocation* allocConstruct_impl(u32 blockOffset, u32 size) {
		Block* block = blockAt(blockOffset);
		u32 offset = block->end();
		if (block->size != 0)
			blockLastAlloc_impl(blockOffset)->next = offset;
		block->size += size;
		return std::construct_at(
		    reinterpret_cast<Allocation*>(m_data + offset),
		    blockOffset, tx::InvalidU32);
	}
	// must be called with at least one allocation
	Allocation* blockLastAlloc_impl(u32 blockOffset) {
		Allocation* curr = allocAt(blockOffset + sizeof(Block));
		while (curr->next != tx::InvalidU32)
			curr = allocAt(curr->next);
		return curr;
	}
	// must be called with at least two allocation
	Allocation* blockSecondLastAlloc_impl(u32 blockOffset) {
		Allocation* curr = allocAt(blockOffset + sizeof(Block));
		while (curr->next != tx::InvalidU32) {
			Allocation* next = allocAt(curr->next);
			if (next->next == tx::InvalidU32) return curr;
			curr = next;
		}
		// one allocation or data corruption
		std::unreachable();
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