#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace cellforge::testutil {

struct DifferentialFailure
{
	std::string field;
	std::string detail;
};

class DifferentialReport
{
public:
	void add(std::string field, std::string detail)
	{
		failures_.push_back({std::move(field), std::move(detail)});
	}

	template <typename T>
	void value(const char* field, const T& expected, const T& actual)
	{
		if (expected == actual)
		{
			return;
		}
		std::ostringstream detail;
		detail << "expected " << expected << ", got " << actual;
		add(field, detail.str());
	}

	void bytes(const char* field, const void* expected, const void* actual, std::size_t size)
	{
		const auto* e = static_cast<const unsigned char*>(expected);
		const auto* a = static_cast<const unsigned char*>(actual);
		for (std::size_t i = 0; i < size; ++i)
		{
			if (e[i] != a[i])
			{
				std::ostringstream detail;
				detail << "byte mismatch at " << i << ": expected " << static_cast<int>(e[i]) << ", got "
				       << static_cast<int>(a[i]);
				add(field, detail.str());
				return;
			}
		}
	}

	bool empty() const
	{
		return failures_.empty();
	}

	void expect_empty(const char* tag) const
	{
		for (const DifferentialFailure& failure : failures_)
		{
			ADD_FAILURE() << tag << " " << failure.field << ": " << failure.detail;
		}
	}

private:
	std::vector<DifferentialFailure> failures_;
};

template <typename State, typename Result>
struct DifferentialRun
{
	State& reference_state;
	State& candidate_state;
	Result reference;
	Result candidate;
};

template <typename State, typename Result, typename ReferenceRunner, typename CandidateRunner>
DifferentialRun<State, Result> run_differential(State& reference_state, State& candidate_state,
                                                ReferenceRunner&& reference_runner,
                                                CandidateRunner&& candidate_runner,
                                                std::uint64_t max_steps)
{
	return {reference_state, candidate_state,
	        std::forward<ReferenceRunner>(reference_runner)(reference_state, max_steps),
	        std::forward<CandidateRunner>(candidate_runner)(candidate_state, max_steps)};
}

}
