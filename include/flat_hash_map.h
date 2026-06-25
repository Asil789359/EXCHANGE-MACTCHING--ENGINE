#pragma once

#include <cstdint>
#include <cstddef>
#include <new>
#include <stdexcept>
#include <utility>

namespace exchange {

template <typename T>
class FlatHashMap {
public:
    struct Entry {
        uint64_t key{0}; // 0 indicates empty
        T value{};
    };

private:
    Entry* m_entries{nullptr};
    size_t m_capacity{0};
    size_t m_mask{0};
    size_t m_size{0};

    // Fast hash mixer for 64-bit keys
    inline size_t hash(uint64_t x) const {
        x ^= x >> 30;
        x *= 0xbf58476d1ce4e5b9ULL;
        x ^= x >> 27;
        x *= 0x94d049bb133111ebULL;
        x ^= x >> 31;
        return static_cast<size_t>(x);
    }

public:
    explicit FlatHashMap(size_t capacity) {
        // Enforce capacity to be a power of two
        if ((capacity & (capacity - 1)) != 0) {
            size_t pow2 = 1;
            while (pow2 < capacity) {
                pow2 <<= 1;
            }
            capacity = pow2;
        }
        
        m_capacity = capacity;
        m_mask = capacity - 1;
        m_entries = new Entry[m_capacity]();
    }

    ~FlatHashMap() {
        delete[] m_entries;
    }

    // Disable copy
    FlatHashMap(const FlatHashMap&) = delete;
    FlatHashMap& operator=(const FlatHashMap&) = delete;

    // Enable move
    FlatHashMap(FlatHashMap&& other) noexcept
        : m_entries(other.m_entries),
          m_capacity(other.m_capacity),
          m_mask(other.m_mask),
          m_size(other.m_size) {
        other.m_entries = nullptr;
        other.m_capacity = 0;
        other.m_mask = 0;
        other.m_size = 0;
    }

    FlatHashMap& operator=(FlatHashMap&& other) noexcept {
        if (this != &other) {
            delete[] m_entries;
            m_entries = other.m_entries;
            m_capacity = other.m_capacity;
            m_mask = other.m_mask;
            m_size = other.m_size;
            other.m_entries = nullptr;
            other.m_capacity = 0;
            other.m_mask = 0;
            other.m_size = 0;
        }
        return *this;
    }

    void clear() {
        for (size_t i = 0; i < m_capacity; ++i) {
            m_entries[i].key = 0;
            m_entries[i].value = T{};
        }
        m_size = 0;
    }

    // Insert key-value pair, returns true if new element inserted, false if overwritten
    bool insert(uint64_t key, T value) {
        if (key == 0) {
            throw std::invalid_argument("Key 0 is reserved for empty slot");
        }

        // To maintain sub-microsecond probe times, keep load factor <= 0.65.
        // In this high-performance context, the size should be pre-sized properly.
        if (m_size * 10 >= m_capacity * 7) {
            // If the user runs out of space, we throw. 
            // In benchmark, we make sure to pre-allocate plenty of slots.
            throw std::runtime_error("FlatHashMap capacity exceeded maximum load factor (70%)");
        }

        size_t idx = hash(key) & m_mask;
        while (m_entries[idx].key != 0) {
            if (m_entries[idx].key == key) {
                m_entries[idx].value = value;
                return false; // Overwritten
            }
            idx = (idx + 1) & m_mask;
        }

        m_entries[idx].key = key;
        m_entries[idx].value = value;
        m_size++;
        return true; // New insertion
    }

    // Find value by key, returns default value (usually nullptr) if not found
    T find(uint64_t key) const {
        if (key == 0) return T{};

        size_t idx = hash(key) & m_mask;
        while (m_entries[idx].key != 0) {
            if (m_entries[idx].key == key) {
                return m_entries[idx].value;
            }
            idx = (idx + 1) & m_mask;
        }
        return T{};
    }

    // Erase a key using backward-shifting deletion to maintain linear probing invariants
    bool erase(uint64_t key) {
        if (key == 0) return false;

        size_t i = hash(key) & m_mask;
        while (m_entries[i].key != 0) {
            if (m_entries[i].key == key) {
                m_entries[i].key = 0;
                m_entries[i].value = T{};
                m_size--;

                // Close the gap in the probe chain (backward shifting deletion)
                size_t j = (i + 1) & m_mask;
                while (m_entries[j].key != 0) {
                    uint64_t k = m_entries[j].key;
                    size_t k_ideal = hash(k) & m_mask;

                    // If i is circularly between k_ideal and j, move entry from j to i
                    if (((i - k_ideal) & m_mask) < ((j - k_ideal) & m_mask)) {
                        m_entries[i] = m_entries[j];
                        m_entries[j].key = 0;
                        m_entries[j].value = T{};
                        i = j;
                    }
                    j = (j + 1) & m_mask;
                }
                return true; // Erased
            }
            i = (i + 1) & m_mask;
        }
        return false; // Not found
    }

    size_t size() const { return m_size; }
    size_t capacity() const { return m_capacity; }
    bool empty() const { return m_size == 0; }
};

} // namespace exchange
