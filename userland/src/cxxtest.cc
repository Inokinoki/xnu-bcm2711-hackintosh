// Do C++ exceptions work in this userland (libc++abi + LLVM libunwind on our dyld)? libobjc2's probe of the C++
// exception class failed to catch its own exception, so check plain C++ on its own: catch by value type, by
// a hidden-visibility type (Apple arm64 compares those by name), by base class, catch (...), and through a
// destructor cleanup. Prints "cxxtest: <name> ok" per check and CXXTEST-PASS at the end.
#include <cstdio>
#include <stdexcept>

namespace {
struct __attribute__((visibility("hidden"))) Hidden {
	int v;
};
}
struct Base {
	virtual ~Base() {}
	int code = 1;
};
struct Derived : Base {
	Derived() { code = 7; }
};

static int failures;
static int destroyed;

static void
check(const char *name, bool ok)
{
	std::printf("cxxtest: %s %s\n", name, ok ? "ok" : "FAILED");
	std::fflush(stdout);
	if (!ok) {
		failures++;
	}
}

struct Guard {
	~Guard() { destroyed++; }
};

__attribute__((noinline)) static void
throw_int() { throw 42; }
__attribute__((noinline)) static void
throw_hidden() { throw Hidden{5}; }
__attribute__((noinline)) static void
throw_derived() { Guard g; throw Derived(); }

int
main()
{
	std::printf("cxxtest: start\n");
	std::fflush(stdout);
	int got = 0;
	try {
		throw_int();
	} catch (int v) {
		got = v;
	}
	check("catch int", got == 42);

	got = 0;
	try {
		throw_hidden();
	} catch (Hidden h) {
		got = h.v;
	}
	check("catch hidden-visibility type", got == 5);

	got = 0;
	try {
		throw_derived();
	} catch (Base &b) {
		got = b.code;
	}
	check("catch by base, cleanup ran", got == 7 && destroyed == 1);

	got = 0;
	try {
		throw std::runtime_error("x");
	} catch (...) {
		got = 1;
	}
	check("catch (...)", got == 1);

	if (failures == 0) {
		std::printf("cxxtest: CXXTEST-PASS\n");
	}
	return failures != 0;
}
