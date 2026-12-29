// ABI 4 C++20 smoke: virtual dispatch and a few C++20 features, without a
// C++ runtime or constructors. init() logs "rep4 cpp20 OK" or
// "rep4 cpp20 FAIL" and fails the start in the second case.
#include <array>
#include <concepts>
#include <cstdint>
#include <span>

#include "rep/rep4.h"

REP4_MANIFEST(rep4_manifest, 0, REP4_REQUIRE(REP_SVC_CORE, 1, 0, 0, 0));

namespace {

// Interfaces have no virtual destructor: it would need operator delete.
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

volatile uint32_t seed; // keeps the calls virtual and the values at run time

bool check()
{
    const Options options{.first = seed, .count = 2};
    std::array<uint32_t, 2> areas{};
    for (uint32_t i = 0; i < options.count; i++) {
        areas[i] = shapes[(options.first + i) % shapes.size()]->area();
    }
    Square local{seed + 4};
    const Shape *shape = seed ? static_cast<const Shape *>(&rectangle) : &local;
    return sum<uint32_t>(areas) == expected_total() && shape->area() == 16;
}

const rep_core_v1_t *core;

int32_t init(const rep_context_v4_t *context)
{
    static const char pass[] = "rep4 cpp20 OK";
    static const char fail[] = "rep4 cpp20 FAIL";
    const bool ok = check();
    (void)core->log(context->instance, ok ? REP_LOG_INFO : REP_LOG_ERROR, ok ? pass : fail,
                    ok ? sizeof(pass) - 1 : sizeof(fail) - 1);
    return ok ? REP_OK : REP_ERR_INVALID;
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
