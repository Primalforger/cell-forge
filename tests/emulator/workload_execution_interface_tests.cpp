#include "../../src/accelerator/adapter/workload_execution_interface.h"

#include "../../src/accelerator/adapter/execution_adapter.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <type_traits>

using namespace cellforge;

namespace {

WorkloadIOInterface make_test_workload_io()
{
	WorkloadIOInterface io;
	io.inputs.push_back({"a", WorkloadBufferKind::input, 32, 16});
	io.inputs.push_back({"b", WorkloadBufferKind::input, 16, 4});
	io.outputs.push_back({"c", WorkloadBufferKind::output, 16, 16});
	return io;
}

WorkloadExecutionRequest make_test_request()
{
	WorkloadExecutionRequest request;
	request.workload = "workload.test";
	request.backend = "cpu";
	request.input_bytes = 48;
	request.output_bytes = 16;
	request.launch_count = 1;
	request.block_count = 2;
	request.thread_count = 8;
	request.execution_steps = 12;
	return request;
}

}

TEST(WorkloadExecutionInterface, DescribesBoundedWorkloadInputAndOutputBuffers)
{
	const WorkloadIOInterface io = make_test_workload_io();
	EXPECT_TRUE(workload_io_valid(io));
	EXPECT_EQ(workload_input_bytes(io), 48u);
	EXPECT_EQ(workload_output_bytes(io), 16u);

	const std::string json = to_workload_io_json(io);
	EXPECT_EQ(json, to_workload_io_json(io));
	EXPECT_NE(json.find("\"valid\":true"), std::string::npos);
	EXPECT_NE(json.find("\"total_input_bytes\":48"), std::string::npos);
	EXPECT_NE(json.find("\"total_output_bytes\":16"), std::string::npos);

	WorkloadIOInterface invalid = io;
	invalid.inputs[0].name.clear();
	EXPECT_FALSE(workload_io_valid(invalid));

	invalid = io;
	invalid.inputs[0].bytes = 0;
	EXPECT_FALSE(workload_io_valid(invalid));

	invalid = io;
	invalid.outputs[0].alignment = 3;
	EXPECT_FALSE(workload_io_valid(invalid));

	invalid = io;
	invalid.inputs[0].kind = WorkloadBufferKind::output;
	EXPECT_FALSE(workload_io_valid(invalid));
}

TEST(WorkloadExecutionInterface, BuildsBoundedExecutionPlanFromWorkloadIO)
{
	const WorkloadIOInterface io = make_test_workload_io();
	WorkloadExecutionRequest request = make_test_request();
	request.input_bytes = workload_input_bytes(io);
	request.output_bytes = workload_output_bytes(io);

	const BoundedWorkloadExecutionAdapter adapter;
	const WorkloadExecutionPlan plan = adapter.plan(request);
	EXPECT_TRUE(plan.valid);
	EXPECT_EQ(plan.workload, "workload.test");
	EXPECT_EQ(plan.backend, "cpu");
	EXPECT_EQ(plan.launch_units, 1u);
	EXPECT_EQ(plan.input_transfer_units, 4u);
	EXPECT_EQ(plan.output_transfer_units, 2u);
	EXPECT_EQ(plan.block_units, 2u);
	EXPECT_EQ(plan.thread_units, 8u);
	EXPECT_EQ(plan.execution_units, 12u);
	EXPECT_EQ(plan.total_units, 29u);
}

TEST(WorkloadExecutionInterface, RejectsInvalidExecutionRequestsAndOverBudgetPlans)
{
	const BoundedWorkloadExecutionAdapter adapter;
	EXPECT_FALSE(workload_execution_request_valid(WorkloadExecutionRequest{}));

	WorkloadExecutionRequest request = make_test_request();
	request.workload.clear();
	EXPECT_FALSE(adapter.plan(request).valid);

	request = make_test_request();
	request.backend.clear();
	EXPECT_FALSE(adapter.plan(request).valid);

	request = make_test_request();
	request.launch_count = 0;
	EXPECT_FALSE(adapter.plan(request).valid);

	request = make_test_request();
	request.block_count = 0;
	EXPECT_FALSE(adapter.plan(request).valid);

	request = make_test_request();
	request.thread_count = 0;
	EXPECT_FALSE(adapter.plan(request).valid);

	request = make_test_request();
	request.execution_steps = 0;
	EXPECT_FALSE(adapter.plan(request).valid);

	const BoundedWorkloadExecutionAdapter zero_block(0, 64);
	EXPECT_FALSE(zero_block.plan(make_test_request()).valid);

	const BoundedWorkloadExecutionAdapter over_budget(16, 28);
	EXPECT_FALSE(over_budget.plan(make_test_request()).valid);
}

TEST(WorkloadExecutionInterface, JsonIsStableAndTimingFree)
{
	const BoundedWorkloadExecutionAdapter adapter;
	const std::string json = to_workload_execution_plan_json(adapter.plan(make_test_request()));
	EXPECT_EQ(json, to_workload_execution_plan_json(adapter.plan(make_test_request())));

	const char* expected[] = {
	    "\"valid\"",   "\"workload\"", "\"backend\"", "\"work_units\"", "\"launch\"",
	    "\"input_transfer\"", "\"output_transfer\"", "\"block\"", "\"thread\"",
	    "\"execution\"", "\"total\"",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"",   "\"us\"",     "\"ms\"",       "\"hz\"",
	    "\"fps\"",  "\"gpu\"",  "\"vulkan\"", "\"cuda\"",     "\"host\"",
	    "\"latency\"", "\"speedup\"", "\"utilization\"", "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}

TEST(WorkloadExecutionInterface, DoesNotRegisterOrChangeExistingAdapters)
{
	EXPECT_TRUE(std::is_abstract_v<WorkloadExecutionAdapter>);
	EXPECT_FALSE((std::is_base_of_v<ExecutionAdapter, BoundedWorkloadExecutionAdapter>));

	const BoundedWorkloadExecutionAdapter adapter;
	const WorkloadExecutionPlan plan = adapter.plan(make_test_request());
	EXPECT_TRUE(plan.valid);
	EXPECT_EQ(plan, plan);

	ExecutionAdapterRegistry registry = make_cpu_execution_adapter_registry();
	EXPECT_EQ(registry.descriptors().size(), 1u);
	EXPECT_TRUE(registry.available("cpu"));
	EXPECT_FALSE(registry.available("workload.test"));
	EXPECT_EQ(registry.descriptors().size(), 1u);
}
