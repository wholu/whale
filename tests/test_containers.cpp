#include <cstdint>
#include <string>

#include "whale/core/Array.h"
#include "whale/core/HashMap.h"
#include "test_framework.h"

using namespace whale;

TEST_CASE(array_push_and_index) {
    Array<int> values;
    CHECK(values.empty());
    CHECK(values.size() == 0);

    for (int index = 0; index < 1000; ++index) {
        values.push_back(index);
    }

    CHECK(values.size() == 1000);
    CHECK(values.capacity() >= 1000);
    CHECK(values[0] == 0);
    CHECK(values[500] == 500);
    CHECK(values.back() == 999);

    values.pop_back();
    CHECK(values.size() == 999);
    CHECK(values.back() == 998);

    values.clear();
    CHECK(values.empty());
    CHECK(values.size() == 0);
}

TEST_CASE(array_copy_and_move) {
    Array<int> original;
    for (int index = 0; index < 10; ++index) {
        original.push_back(index);
    }

    Array<int> copy = original;
    CHECK(copy.size() == original.size());
    CHECK(copy[3] == 3);

    copy[3] = 33;
    CHECK(original[3] == 3);
    CHECK(copy[3] == 33);

    Array<int> moved = std::move(copy);
    CHECK(moved.size() == 10);
    CHECK(moved[3] == 33);
    CHECK(copy.size() == 0);
}

TEST_CASE(array_over_aligned_storage) {
    struct alignas(64) OverAligned {
        whale::f32 value = 1.0f;
    };

    Array<OverAligned> values;
    values.push_back(OverAligned{});
    values.push_back(OverAligned{2.0f});

    REQUIRE(values.size() == 2);
    CHECK(reinterpret_cast<std::uintptr_t>(values.data()) % 64 == 0);
    CHECK(values[1].value == 2.0f);
}

TEST_CASE(array_strings_destruct) {
    Array<std::string> strings;
    strings.push_back("alpha");
    strings.emplace_back("beta");
    strings.emplace_back(4, 'x');

    CHECK(strings.size() == 3);
    CHECK(strings[0] == "alpha");
    CHECK(strings[1] == "beta");
    CHECK(strings[2] == "xxxx");

    strings.clear();
    CHECK(strings.empty());
}

TEST_CASE(hash_map_insert_find_erase) {
    HashMap<int, int> map;

    for (int index = 0; index < 1000; ++index) {
        map.insert_or_assign(index, index * 2);
    }

    CHECK(map.size() == 1000);

    for (int index = 0; index < 1000; ++index) {
        const int* value = map.find(index);
        REQUIRE(value != nullptr);
        CHECK(*value == index * 2);
    }

    CHECK(map.find(1001) == nullptr);

    for (int index = 0; index < 1000; index += 2) {
        CHECK(map.erase(index));
    }

    CHECK(map.size() == 500);
    CHECK(map.find(0) == nullptr);
    CHECK(map.find(1) != nullptr);

    for (int index = 0; index < 1000; ++index) {
        map.erase(index);
    }
    CHECK(map.size() == 0);
}

TEST_CASE(hash_map_operator_and_tombstones) {
    HashMap<int, int> map(8);
    map[1] = 10;
    map[2] = 20;
    map[3] = 30;

    CHECK(map.size() == 3);
    CHECK(map[1] == 10);

    map.erase(2);
    CHECK(!map.contains(2));

    // Reuse a tombstone instead of growing forever.
    map[4] = 40;
    map[5] = 50;
    CHECK(map.size() == 4);
    CHECK(map[4] == 40);
    CHECK(map[5] == 50);

    int visited = 0;
    int sum = 0;
    map.for_each([&visited, &sum](const int&, int& value) {
        ++visited;
        sum += value;
    });
    CHECK(visited == 4);
    CHECK(sum == 130);
}

TEST_CASE(hash_map_string_keys) {
    HashMap<std::string, int> map;
    map.insert_or_assign("one", 1);
    map.insert_or_assign("two", 2);
    map.insert_or_assign("three", 3);
    map.insert_or_assign("two", 22);

    CHECK(map.size() == 3);
    const int* two = map.find("two");
    REQUIRE(two != nullptr);
    CHECK(*two == 22);
    CHECK(map.find("missing") == nullptr);
    CHECK(map.erase("one"));
    CHECK(!map.contains("one"));
}
