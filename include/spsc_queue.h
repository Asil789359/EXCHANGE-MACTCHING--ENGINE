#pragma once

#include <atomic>
#include <cstddef>
#include <utility>

namespace exchange {

template <typename T>
class SPSCQueue {
private:
    static constexpr size_t CACHE_LINE_SIZE = 64;

    // Align write and read indices to separate cache lines to avoid false sharing
    alignas(CACHE_LINE_SIZE) std::atomic<size_t> m_write_idx{0};
    alignas(CACHE_LINE_SIZE) std::atomic<size_t> m_read_idx{0};

    // Align buffer pointer and capacity to a separate cache line
    alignas(CACHE_LINE_SIZE) T* m_buffer{nullptr};
    size_t m_capacity{0};
    size_t m_mask{0};

public:
    explicit SPSCQueue(size_t capacity) {
        // Enforce capacity to be a power of two for fast bitwise modulo
        if ((capacity & (capacity - 1)) != 0) {
            size_t pow2 = 1;
            while (pow2 < capacity) {
                pow2 <<= 1;
            }
            capacity = pow2;
        }
        
        m_capacity = capacity;
        m_mask = capacity - 1;
        m_buffer = new T[capacity];
    }

    ~SPSCQueue() {
        delete[] m_buffer;
    }

    // Disable copy
    SPSCQueue(const SPSCQueue&) = delete;
    SPSCQueue& operator=(const SPSCQueue&) = delete;

    // Disable move
    SPSCQueue(SPSCQueue&&) = delete;
    SPSCQueue& operator=(SPSCQueue&&) = delete;

    // Push an item to the queue (called by Producer thread)
    bool write(const T& val) {
        const size_t curr_write = m_write_idx.load(std::memory_order_relaxed);
        const size_t curr_read = m_read_idx.load(std::memory_order_acquire);

        // Queue is full if write index has wrapped and caught up to read index
        if ((curr_write - curr_read) >= m_capacity) {
            return false;
        }

        m_buffer[curr_write & m_mask] = val;
        m_write_idx.store(curr_write + 1, std::memory_order_release);
        return true;
    }

    // Emplace an item into the queue (called by Producer thread)
    template <typename... Args>
    bool emplace(Args&&... args) {
        const size_t curr_write = m_write_idx.load(std::memory_order_relaxed);
        const size_t curr_read = m_read_idx.load(std::memory_order_acquire);

        if ((curr_write - curr_read) >= m_capacity) {
            return false;
        }

        m_buffer[curr_write & m_mask] = T(std::forward<Args>(args)...);
        m_write_idx.store(curr_write + 1, std::memory_order_release);
        return true;
    }

    // Pop an item from the queue (called by Consumer thread)
    bool read(T& val) {
        const size_t curr_read = m_read_idx.load(std::memory_order_relaxed);
        const size_t curr_write = m_write_idx.load(std::memory_order_acquire);

        // Queue is empty if read index has caught up to write index
        if (curr_read == curr_write) {
            return false;
        }

        val = m_buffer[curr_read & m_mask];
        m_read_idx.store(curr_read + 1, std::memory_order_release);
        return true;
    }

    size_t size() const {
        const size_t w = m_write_idx.load(std::memory_order_relaxed);
        const size_t r = m_read_idx.load(std::memory_order_relaxed);
        return (w > r) ? (w - r) : 0;
    }

    bool empty() const {
        return m_write_idx.load(std::memory_order_relaxed) == m_read_idx.load(std::memory_order_relaxed);
    }

    size_t capacity() const {
        return m_capacity;
    }
};

} // namespace exchange
