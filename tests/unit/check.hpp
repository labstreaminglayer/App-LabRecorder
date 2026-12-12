#pragma once
// Minimal test helper: works in Release builds, where assert() is compiled out.
#include <iostream>

inline int check_failures = 0;
#define CHECK(cond)                                                                      \
	do {                                                                                 \
		if (!(cond)) {                                                                   \
			std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " #cond "\n";   \
			++check_failures;                                                            \
		}                                                                                \
	} while (0)
#define CHECK_EQ(a, b)                                                                   \
	do {                                                                                 \
		const auto &a_ = (a);                                                            \
		const auto &b_ = (b);                                                            \
		if (!(a_ == b_)) {                                                               \
			std::cerr << __FILE__ << ':' << __LINE__ << ": " #a " == " #b " failed: '"    \
					  << a_ << "' vs '" << b_ << "'\n";                                  \
			++check_failures;                                                            \
		}                                                                                \
	} while (0)
