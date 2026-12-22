// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
// A very small test harness: TEST(name) { CHECK(...); }
#pragma once

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace fptest {

// How this program was started
extern const char *program;

struct Case
{
	const char *name;
	void (*fn)();
};

inline std::vector<Case> &cases()
{
	static std::vector<Case> list;
	return list;
}

inline int &failures()
{
	static int count = 0;
	return count;
}

struct Registrar
{
	Registrar(const char *name, void (*fn)()) { cases().push_back({name, fn}); }
};

inline void fail(const char *file, int line, const std::string &what)
{
	failures()++;
	std::printf("    FAILED %s:%d: %s\n", file, line, what.c_str());
}

template<typename A, typename B>
void check_eq(const A &a, const B &b, const char *as, const char *bs, const char *file, int line)
{
	if(!(a == b))
		fail(file, line, std::string(as) + " == " + bs);
}

inline void check_near(double a, double b, double eps, const char *as, const char *bs, const char *file, int line)
{
	if(std::fabs(a - b) > eps)
		fail(file, line, std::string(as) + " ~= " + bs + " (" + std::to_string(a) + " vs " + std::to_string(b) + ")");
}

} // namespace fptest

#define TEST(name) \
	static void test_##name(); \
	static fptest::Registrar registrar_##name(#name, test_##name); \
	static void test_##name()

#define CHECK(cond) \
	do { if(!(cond)) fptest::fail(__FILE__, __LINE__, #cond); } while(0)
#define CHECK_EQ(a, b) fptest::check_eq((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_NEAR(a, b, eps) fptest::check_near((a), (b), (eps), #a, #b, __FILE__, __LINE__)
