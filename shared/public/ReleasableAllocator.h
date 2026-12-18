#pragma once

#include <vector>
#include <memory>
#include <cassert>
#include <new>
#include <type_traits>

struct ReleasableBufferDeleter {
    template<typename T>
    void operator()(T* data) const noexcept {
        static_assert(std::is_trivially_destructible_v<T>);
        static_assert(alignof(T) <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);
        // std::allocator allocates raw storage, not a single T or a new T[].
        ::operator delete(static_cast<void*>(data));
    }
};

template<typename T>
using ReleasableBuffer = std::unique_ptr<T, ReleasableBufferDeleter>;

/** 
 * ReleasableAllocator is a pseudo-allocator for std::vector, allowing to move
 * the owned data out of a std::vector instance.
 *
 * Released buffers require trivially destructible types without extended alignment.
 *
 * Usage Example:
 *
 * std::vector<int, ReleasableAllocator<int>> exampleVec;
 * // ... use vector as usual, e.g. exampleVec.push_back(...);
 * auto exampleData = ReleasableAllocator<int>::release(std::move(exampleVec));
 *
 * */
template<class T>
class ReleasableAllocator
{
public:
    using value_type = T;
 
    ReleasableAllocator() 
      : released(nullptr)
    {}

private:
    ReleasableAllocator(T *released) 
      : released(released)
    {}
    
public:
 
    [[nodiscard]] T* allocate(std::size_t n)
    {
        return std::allocator<T>().allocate(n);
    }
    
    void deallocate(T* p, std::size_t n) noexcept
    {
        assert(released == nullptr || p == released);
        if(p == released) {
            return;
        }
        std::allocator<T>().deallocate(p, n);
    }
    
    static ReleasableBuffer<T> release(std::vector<T, ReleasableAllocator<T>>&& v) noexcept
    {
        // Note: there is no write-acccess to the allocator instance. 
        // Instead, we create a new vector instance with a modified allocator instance.
        ReleasableAllocator<T> alloc(v.data());
        std::vector<T, ReleasableAllocator<T>> vv(std::move(v), alloc);
        assert(v.data() == nullptr);
        assert(vv.get_allocator().released == alloc.released);
        assert(vv.get_allocator().released == vv.data());
        return ReleasableBuffer<T>{vv.data()};
    }

private:
    // Data that should be ignored in a #deallocate call during #release.
    T* released;
};

template<typename T>
bool operator==(const ReleasableAllocator<T>& a, const ReleasableAllocator<T>& b) {
    return true;
}
