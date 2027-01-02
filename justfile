set positional-arguments

cc := "gcc-14"
sources := "src/cli/cli.c src/run/run.c src/run/privileges.c src/run/lock.c src/energy/energy.c src/cgroup/cgroup.c src/hw/hw.c src/hw/perf.c src/output/output.c src/util/util.c"
cflags := "-std=c17 -D_GNU_SOURCE -O2 -g -Wall -Wextra -Werror -Wshadow -Wconversion -Wsign-conversion -Wformat=2 -Wstrict-prototypes -Wmissing-prototypes -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -fstack-protector-strong -fstack-clash-protection -fcf-protection=full"
release := "-fPIE -static-pie -Wl,-z,relro,-z,now,-z,noexecstack"
# Test builds may redirect the kernel paths. They are never installed.
testing := "-DRAPL_TESTING -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer"

# Install the pinned tools into .toolchains/ and check the compiler
install:
    bash scripts/bootstrap.sh
    @command -v {{cc}} >/dev/null || { echo "install: {{cc}} not found (apt install gcc-14 libc6-dev)" >&2; exit 1; }

# Build the static release binary build/release/rapl
build:
    mkdir -p build/release
    {{cc}} {{cflags}} {{release}} -o build/release/rapl src/cli/main.c {{sources}}

# Build the sanitizer test binaries into build/test/
build-test:
    mkdir -p build/test
    {{cc}} {{cflags}} {{testing}} -o build/test/rapl-test src/cli/main.c {{sources}}
    {{cc}} {{cflags}} {{testing}} -o build/test/unit tests/unit.c {{sources}}

# Static analysis and script checks
lint:
    # -fanalyzer only runs when code is generated, so objects are built.
    mkdir -p build/analyze
    for file in src/cli/main.c {{sources}}; do {{cc}} {{cflags}} -fanalyzer -c -o build/analyze/$(basename "$file" .c).o "$file" || exit 1; done
    for file in src/cli/main.c tests/unit.c {{sources}}; do {{cc}} {{cflags}} -DRAPL_TESTING -fanalyzer -c -o build/analyze/$(basename "$file" .c)-test.o "$file" || exit 1; done
    .toolchains/shellcheck/shellcheck -x scripts/*.sh tests/*.sh

# Unit and integration tests; cgroup tests are skipped if no cgroup is delegated to the user
test: build build-test
    build/test/unit
    bash tests/schema.sh
    bash tests/integration.sh

# The same tests as root, including privilege dropping; run with sudo after `just test`
test-root:
    bash tests/integration.sh root

# Everything that CI runs for a pull request, except test-root
ci: lint test

# Run the release binary: just run --output FILE --order 1 --cores multi -- COMMAND
run *arguments: build
    build/release/rapl "$@"
