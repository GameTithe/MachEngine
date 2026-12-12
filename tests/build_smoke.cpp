#include <cstdlib>
#include <expected>

static_assert(sizeof(void*) == 8, "The build smoke test requires a 64-bit target.");

int main()
{
    const std::expected<int, int> success{42};
    const std::expected<int, int> failure{std::unexpected{1}};
    return success.value_or(0) == 42 && failure.value_or(0) == 0
        ? EXIT_SUCCESS : EXIT_FAILURE;
}
