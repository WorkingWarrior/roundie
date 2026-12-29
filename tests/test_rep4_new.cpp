// Host test of sdk/src/rep4_new.cpp on a fake core alloc() and release().
#include <assert.h>
#include <initializer_list>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include "rep/rep4_heap.hpp"

namespace {

alignas(64) unsigned char arena[4096];
void *live; // the one block of the fake core, or nullptr
uint32_t asked;
int32_t refusal; // what alloc() returns instead of a block

int32_t fake_alloc(uint32_t instance, uint32_t bytes, void **out)
{
    assert(instance == 7 && live == nullptr);
    asked = bytes;
    *out = nullptr;
    if (refusal != REP_OK) {
        return refusal;
    }
    if (bytes > sizeof(arena) - 4) {
        return REP_ERR_LIMIT;
    }
    *out = live = arena + 4; // aligned to 4 only, as core alloc() promises
    return REP_OK;
}

int32_t fake_release(uint32_t instance, void *pointer)
{
    assert(instance == 7);
    if (pointer != live) {
        return REP_ERR_INVALID;
    }
    live = nullptr;
    return REP_OK;
}

const rep_core_v1_t core = [] {
    rep_core_v1_t table{};
    table.alloc = fake_alloc;
    table.release = fake_release;
    return table;
}();

struct Base {
    virtual ~Base() = default;
};

int destroyed;

struct Derived final : Base {
    ~Derived() override { destroyed++; }
    uint64_t value = 5;
};

struct alignas(64) Wide {
    char bytes[64];
};

void inside(const void *pointer, size_t size, size_t alignment)
{
    const unsigned char *bytes = static_cast<const unsigned char *>(pointer);
    assert(reinterpret_cast<uintptr_t>(pointer) % alignment == 0);
    assert(bytes >= static_cast<unsigned char *>(live) + sizeof(void *));
    assert(bytes + size <= static_cast<unsigned char *>(live) + asked);
}

template <class Call>
void traps(Call call)
{
    const pid_t child = fork();
    assert(child >= 0);
    if (child == 0) {
        call();
        _exit(0);
    }
    int status = 0;
    assert(waitpid(child, &status, 0) == child);
    assert(WIFSIGNALED(status) && (WTERMSIG(status) == SIGILL || WTERMSIG(status) == SIGTRAP));
}

void *volatile sink; // keeps the compiler from removing new and delete pairs

} // namespace

int main()
{
    // Before heap_bind: nothrow reports, plain new traps.
    assert(new (std::nothrow) int == nullptr);
    traps([] { sink = new int; });
    rep4::heap_bind(&core, 7);

    Base *object = new Derived;
    sink = object;
    inside(object, sizeof(Derived), __STDCPP_DEFAULT_NEW_ALIGNMENT__);
    delete object; // through the base
    assert(destroyed == 1 && live == nullptr);

    char *array = new char[100];
    sink = array;
    inside(array, 100, __STDCPP_DEFAULT_NEW_ALIGNMENT__);
    delete[] array;

    Wide *wide = new Wide;
    sink = wide;
    inside(wide, sizeof(Wide), alignof(Wide));
    delete wide;
    assert(live == nullptr);

    void *empty = operator new(0);
    assert(empty != nullptr);
    operator delete(empty);
    delete static_cast<int *>(nullptr);

    // Refused by the core: nullptr or a trap, never an unchecked pointer.
    for (const int32_t error : {REP_ERR_LIMIT, REP_ERR_NO_MEMORY, REP_ERR_STOPPING}) {
        refusal = error;
        assert(new (std::nothrow) Derived == nullptr);
        assert(new (std::nothrow) Wide[2] == nullptr);
        traps([] { sink = new Derived; });
    }
    refusal = REP_OK;
    volatile size_t huge = SIZE_MAX - 4;
    assert(operator new(huge, std::nothrow) == nullptr);

    int *twice = new int;
    sink = twice;
    delete twice;
    traps([] { delete static_cast<int *>(sink); });
    return 0;
}
