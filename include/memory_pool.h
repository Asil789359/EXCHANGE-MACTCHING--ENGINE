#pragma once

#include <cstddef>
#include <new>
#include <utility>
#include <stdexcept>

namespace exchange {

template <typename T>
class MemoryPool {
private:
    struct NodeLink {
        NodeLink* next;
    };

    T* m_buffer{nullptr};
    NodeLink* m_free_list{nullptr};
    size_t m_capacity{0};
    size_t m_allocated_count{0};

public:
    explicit MemoryPool(size_t capacity) : m_capacity(capacity) {
        static_assert(sizeof(T) >= sizeof(NodeLink), "Object size must be at least pointer size for intrusive free list");
        
        // Allocate raw aligned memory for the buffer
        m_buffer = static_cast<T*>(::operator new[](m_capacity * sizeof(T)));
        if (!m_buffer) {
            throw std::bad_alloc();
        }
        
        reset();
    }

    ~MemoryPool() {
        // Destroy any remaining active elements
        // (In a matching engine benchmark, we clean up the whole buffer at the end)
        ::operator delete[](m_buffer);
    }

    // Disable copying
    MemoryPool(const MemoryPool&) = delete;
    MemoryPool& operator=(const MemoryPool&) = delete;
    
    // Enable moving
    MemoryPool(MemoryPool&& other) noexcept 
        : m_buffer(other.m_buffer),
          m_free_list(other.m_free_list),
          m_capacity(other.m_capacity),
          m_allocated_count(other.m_allocated_count) {
        other.m_buffer = nullptr;
        other.m_free_list = nullptr;
        other.m_capacity = 0;
        other.m_allocated_count = 0;
    }

    MemoryPool& operator=(MemoryPool&& other) noexcept {
        if (this != &other) {
            if (m_buffer) {
                ::operator delete[](m_buffer);
            }
            m_buffer = other.m_buffer;
            m_free_list = other.m_free_list;
            m_capacity = other.m_capacity;
            m_allocated_count = other.m_allocated_count;
            other.m_buffer = nullptr;
            other.m_free_list = nullptr;
            other.m_capacity = 0;
            other.m_allocated_count = 0;
        }
        return *this;
    }

    void reset() {
        m_free_list = nullptr;
        m_allocated_count = 0;
        
        // Link all objects in the buffer into the free list
        char* curr = reinterpret_cast<char*>(m_buffer);
        for (size_t i = 0; i < m_capacity; ++i) {
            NodeLink* link = reinterpret_cast<NodeLink*>(curr);
            link->next = m_free_list;
            m_free_list = link;
            curr += sizeof(T);
        }
    }

    template <typename... Args>
    T* allocate(Args&&... args) {
        if (m_free_list == nullptr) {
            return nullptr; // Out of memory
        }
        
        NodeLink* link = m_free_list;
        m_free_list = m_free_list->next;
        
        T* obj = reinterpret_cast<T*>(link);
        // Placement new to construct the object in place
        new (obj) T(std::forward<Args>(args)...);
        m_allocated_count++;
        return obj;
    }

    void deallocate(T* ptr) {
        if (ptr == nullptr) return;
        
        // Call the destructor of the object
        ptr->~T();
        
        NodeLink* link = reinterpret_cast<NodeLink*>(ptr);
        link->next = m_free_list;
        m_free_list = link;
        m_allocated_count--;
    }

    size_t capacity() const { return m_capacity; }
    size_t allocated_count() const { return m_allocated_count; }
    size_t free_count() const { return m_capacity - m_allocated_count; }
};

} // namespace exchange
