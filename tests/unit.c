/* Unit tests of the parts that need no privileges. */
#include "../src/energy/energy.h"
#include "../src/output/output.h"
#include "../src/util/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "unit: line %d: %s\n", __LINE__, #condition); \
            failures++; \
        } \
    } while (0)

static void wraparound(void) {
    struct energy_domain domain = {.range = 1000, .last = 100};
    CHECK(energy_add(&domain, 400) && domain.total == 300);
    CHECK(energy_add(&domain, 400) && domain.total == 300);
    CHECK(energy_add(&domain, 50) && domain.total == 950); /* one wraparound */
    CHECK(energy_add(&domain, 900) && domain.total == 1800);
    CHECK(energy_add(&domain, 100) && domain.total == 2000); /* a second one */
    CHECK(energy_add(&domain, 1000) && domain.total == 2900);
    CHECK(energy_add(&domain, 0) && domain.total == 2900);
    CHECK(!energy_add(&domain, 1001)); /* above the range of the counter */
    domain.total = UINT64_MAX;
    CHECK(!energy_add(&domain, 5));
}

static void numbers(void) {
    uint64_t value;
    CHECK(parse_u64("18446744073709551615\n", &value) && value == UINT64_MAX);
    CHECK(!parse_u64("18446744073709551616", &value));
    CHECK(!parse_u64("", &value));
    CHECK(!parse_u64("-1", &value));
    CHECK(!parse_u64("+1", &value));
    CHECK(!parse_u64(" 1", &value));
    CHECK(!parse_u64("1x", &value));
    CHECK(!parse_u64("1\n2", &value));
}

static void add(unsigned cpu, void *context) {
    *(unsigned long *)context |= 1ul << cpu;
}

static void cpu_lists(void) {
    unsigned long set = 0;
    CHECK(parse_cpu_list("0-2,5\n", add, &set) && set == 0x27);
    CHECK(!parse_cpu_list("1-", add, &set));
    CHECK(!parse_cpu_list("a", add, &set));
    CHECK(!parse_cpu_list("999999999999", add, &set));
    CHECK(!parse_cpu_list("1;2", add, &set));
}

static void expect_string(const char *input, size_t maximum, const char *expected) {
    char *out = NULL;
    size_t size = 0;
    FILE *file = open_memstream(&out, &size);
    if (file == NULL) {
        abort();
    }
    bool ok = output_string(file, input, maximum);
    fclose(file);
    CHECK(expected != NULL ? ok && strcmp(out, expected) == 0 : !ok);
    free(out);
}

static void strings(void) {
    expect_string("plain", 8, "\"plain\"");
    expect_string("a\"b\\c\n\t\x01\x7f", 16, "\"a\\\"b\\\\c\\u000a\\u0009\\u0001\\u007f\"");
    expect_string("\xc3\xa4\xe2\x82\xac\xf0\x9f\x98\x80", 3, "\"\xc3\xa4\xe2\x82\xac\xf0\x9f\x98\x80\"");
    expect_string("toolong", 6, NULL);
    expect_string("", 8, NULL);
    expect_string("\xff", 8, NULL);
    expect_string("\xc0\xaf", 8, NULL);     /* overlong */
    expect_string("\xed\xa0\x80", 8, NULL); /* surrogate */
    expect_string("\xe2\x82", 8, NULL);     /* truncated */
}

int main(void) {
    wraparound();
    numbers();
    cpu_lists();
    strings();
    if (failures != 0) {
        return 1;
    }
    puts("unit: ok");
    return 0;
}
