// ABI 4 C++20 smoke: virtual dispatch, new and delete (also through a base
// with a virtual destructor) and a few C++20 features, without a C++ runtime
// or constructors. init() logs "rep4 cpp20 OK" or
// "rep4 cpp20 FAIL step N" and fails the start in the second case.
#include <array>
#include <concepts>
#include <cstdint>
#include <span>

#include "rep/rep4_heap.hpp"

REP4_MANIFEST(rep4_manifest, 0, REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0));

namespace {

// Objects that are never deleted need no virtual destructor.
struct Shape {
    virtual uint32_t area() const = 0;
};

struct Square final : Shape {
    constexpr explicit Square(uint32_t side) : side(side) {}
    uint32_t area() const override { return side * side; }
    uint32_t side;
};

struct Rectangle final : Shape {
    constexpr Rectangle(uint32_t width, uint32_t height) : width(width), height(height) {}
    uint32_t area() const override { return width * height; }
    uint32_t width, height;
};

// Constant-initialised: the loader relocates the vtable and object pointers.
constinit Square square{3};
constinit Rectangle rectangle{2, 5};
constinit std::array<const Shape *, 2> shapes{&square, &rectangle};

template <std::unsigned_integral T>
constexpr T sum(std::span<const T> values)
{
    T total = 0;
    for (T value : values) {
        total += value;
    }
    return total;
}

consteval uint32_t expected_total() { return 3 * 3 + 2 * 5; }

struct Options {
    uint32_t first;
    uint32_t count;
};

// Deleted through the base: the virtual destructor and operator delete.
struct Part {
    virtual ~Part() = default;
    virtual uint32_t value() const = 0;
};

uint32_t parts_destroyed;

struct Counted final : Part {
    explicit Counted(uint32_t number) : number(number) {}
    ~Counted() override { parts_destroyed++; }
    uint32_t value() const override { return number; }
    uint64_t number; // needs 8-byte alignment, more than core alloc() gives
};

volatile uint32_t seed; // keeps the calls virtual and the values at run time

// The compiler may remove a new and delete pair and assume that it succeeded.
// A pointer stored here has to come from the allocator.
void *volatile escaped;

// check() and check_heap() return 0, or the number of the step that failed.
uint32_t check_heap()
{
    // More rounds than the 4096-byte quota could hold without release.
    for (uint32_t i = 0; i < 500; i++) {
        Counted *part = new (std::nothrow) Counted(seed + i);
        escaped = part;
        if (part == nullptr) {
            return 3; // no memory
        }
        const Part *base = part;
        const bool right = base->value() == i &&
            reinterpret_cast<uintptr_t>(part) % alignof(Counted) == 0;
        delete base;
        if (!right) {
            return 4; // wrong value or alignment
        }
    }
    if (parts_destroyed != 500) {
        return 5; // virtual destructor
    }
    // Plain new, which traps instead of returning nullptr.
    const Part *plain = new Counted(seed);
    escaped = const_cast<Part *>(plain);
    delete plain;
    // Over the quota: nothrow new reports it.
    uint8_t *huge = new (std::nothrow) uint8_t[seed + 1024 * 1024];
    escaped = huge;
    const bool refused = huge == nullptr;
    delete[] huge;
    return refused ? 0 : 6;
}

uint32_t check()
{
    const Options options{.first = seed, .count = 2};
    std::array<uint32_t, 2> areas{};
    for (uint32_t i = 0; i < options.count; i++) {
        areas[i] = shapes[(options.first + i) % shapes.size()]->area();
    }
    if (sum<uint32_t>(areas) != expected_total()) {
        return 1; // concept, span, constant-initialised virtual objects
    }
    Square local{seed + 4};
    const Shape *shape = seed ? static_cast<const Shape *>(&rectangle) : &local;
    return shape->area() == 16 ? 0 : 2;
}

const rep_core_v1_t *core;

int32_t init(const rep_context_v4_t *context)
{
    static const char pass[] = "rep4 cpp20 OK";
    char fail[] = "rep4 cpp20 FAIL step ?";
    rep4::heap_bind(core, context->instance);
    uint32_t step = check();
    if (step == 0) {
        step = check_heap();
    }
    fail[sizeof(fail) - 2] = static_cast<char>('0' + step);
    (void)core->log(context->instance, step ? REP_LOG_ERROR : REP_LOG_INFO, step ? fail : pass,
                    step ? sizeof(fail) - 1 : sizeof(pass) - 1);
    return step ? REP_ERR_INVALID : REP_OK;
}

int32_t ignore(const rep_context_v4_t *) { return REP_OK; }
int32_t on_event(const rep_context_v4_t *, const rep_event_v4_t *) { return REP_OK; }

constexpr rep_descriptor_v4_t descriptor{
    .abi = REP4_ABI, .struct_size = sizeof(rep_descriptor_v4_t),
    .init = init, .start = ignore, .on_event = on_event, .suspend = ignore,
    .resume = ignore, .stop = ignore, .destroy = ignore,
};

} // namespace

extern "C" __attribute__((visibility("default")))
const rep_descriptor_v4_t *rep_app_entry_v4(const rep_core_v1_t *table)
{
    if (table == nullptr || table->header.service != REP_SVC_CORE || table->header.major != 1 ||
        table->header.struct_size < sizeof(*table)) {
        return nullptr;
    }
    core = table;
    return &descriptor;
}
