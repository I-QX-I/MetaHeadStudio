#include "../src/metahead-framework/papyrus_results.h"
#include <cstdio>
#include <cstring>

int main() {
    metahead_script::Results results;
    const int first = results.NewTicket();
    const int second = results.NewTicket();
    if (first <= 0 || first == second || results.Find(1, first)) return 1;
    MHS_Result value{};
    value.status = MHS_ACTOR_UNLOADED;
    value.actor = 20;
    results.Complete(1, second, value);
    value.actor = 42;
    value.status = MHS_OK;
    value.geometry_active = 1;
    std::strcpy(value.key, "river:short");
    results.Complete(1, first, value);
    const auto saved = results.Find(1, first);
    if (!saved || !saved->geometry_active || saved->actor != 42 ||
        std::strcmp(saved->key, "river:short") || results.Find(2, first)) return 2;
    const auto previous = results.Find(1, second);
    if (!previous || previous->actor != 20 || previous->status != MHS_ACTOR_UNLOADED) return 3;
    for (size_t i = 0; i < metahead_script::Results::capacity - 1; ++i)
        results.Complete(2, results.NewTicket(), value);
    if (results.Find(1, second) || !results.Find(1, first)) return 4;
    results.Complete(2, results.NewTicket(), value);
    if (results.Find(1, first) || results.Find(2, 0)) return 5;
    std::puts("Papyrus results: out-of-order actors, save boundary, repeat reads and bounded eviction passed.");
}
