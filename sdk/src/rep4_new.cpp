// operator new and delete of ABI 4 applications (include/rep/rep4_heap.hpp).
// An exported definition would be bound by symbol name, which the validator
// refuses as an import. <new> declares these with default visibility, so
// sdk/ld/rep4-app.ld makes them local.
#include <cstddef>
#include <cstdint>
#include <new>

#include "rep/rep4_heap.hpp"

namespace {

const rep_core_v1_t *heap_core;
uint32_t heap_instance;

// core alloc() aligns to 4 bytes only. Take `alignment` bytes more, align
// inside the block and keep the block's address in the word before the result.
void *take(std::size_t size, std::size_t alignment) noexcept
{
    void *block = nullptr;
    if (heap_core == nullptr || size > UINT32_MAX - alignment ||
        heap_core->alloc(heap_instance, static_cast<uint32_t>(size + alignment), &block) != REP_OK ||
        block == nullptr) {
        return nullptr;
    }
    const uintptr_t first = reinterpret_cast<uintptr_t>(block) + sizeof(void *);
    void **result = reinterpret_cast<void **>((first + alignment - 1) & ~(alignment - 1));
    result[-1] = block;
    return result;
}

void *take_or_trap(std::size_t size, std::size_t alignment) noexcept
{
    void *result = take(size, alignment);
    if (result == nullptr) {
        __builtin_trap();
    }
    return result;
}

void give(void *pointer) noexcept
{
    if (pointer != nullptr &&
        (heap_core == nullptr ||
         heap_core->release(heap_instance, static_cast<void **>(pointer)[-1]) != REP_OK)) {
        __builtin_trap();
    }
}

constexpr std::size_t usual = __STDCPP_DEFAULT_NEW_ALIGNMENT__;

std::size_t at_least_word(std::align_val_t alignment) noexcept
{
    const std::size_t value = static_cast<std::size_t>(alignment);
    return value < sizeof(void *) ? sizeof(void *) : value;
}

} // namespace

namespace rep4 {

void heap_bind(const rep_core_v1_t *core, uint32_t instance) noexcept
{
    heap_core = core;
    heap_instance = instance;
}

} // namespace rep4

const std::nothrow_t std::nothrow{};

void *operator new(std::size_t size) { return take_or_trap(size, usual); }
void *operator new[](std::size_t size) { return take_or_trap(size, usual); }
void *operator new(std::size_t size, const std::nothrow_t &) noexcept { return take(size, usual); }
void *operator new[](std::size_t size, const std::nothrow_t &) noexcept { return take(size, usual); }
void *operator new(std::size_t size, std::align_val_t alignment)
{
    return take_or_trap(size, at_least_word(alignment));
}
void *operator new[](std::size_t size, std::align_val_t alignment)
{
    return take_or_trap(size, at_least_word(alignment));
}
void *operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    return take(size, at_least_word(alignment));
}
void *operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t &) noexcept
{
    return take(size, at_least_word(alignment));
}

void operator delete(void *pointer) noexcept { give(pointer); }
void operator delete[](void *pointer) noexcept { give(pointer); }
void operator delete(void *pointer, std::size_t) noexcept { give(pointer); }
void operator delete[](void *pointer, std::size_t) noexcept { give(pointer); }
void operator delete(void *pointer, const std::nothrow_t &) noexcept { give(pointer); }
void operator delete[](void *pointer, const std::nothrow_t &) noexcept { give(pointer); }
void operator delete(void *pointer, std::align_val_t) noexcept { give(pointer); }
void operator delete[](void *pointer, std::align_val_t) noexcept { give(pointer); }
void operator delete(void *pointer, std::size_t, std::align_val_t) noexcept { give(pointer); }
void operator delete[](void *pointer, std::size_t, std::align_val_t) noexcept { give(pointer); }
