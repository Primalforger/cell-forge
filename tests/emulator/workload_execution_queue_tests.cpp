#include "../../src/accelerator/queue/workload_execution_queue.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kQueueProgramDigest = 0x9e3779b97f4a7c15ull;

WorkloadIOInterface make_io()
{
	WorkloadIOInterface io;
	io.inputs.push_back({"synthetic.input", WorkloadBufferKind::input, 64u, 16u});
	io.outputs.push_back({"synthetic.output", WorkloadBufferKind::output, 32u, 16u});
	return io;
}

WorkloadCostEstimate make_estimate()
{
	const WorkloadProfile profile =
	    make_workload_profile("synthetic.data_parallel", kQueueProgramDigest, 100u, 20u, 60u, 2u,
	                          10u, 5u, 1u, 2u, 64u, 400u, 200u, 256u, 8u);
	const WorkloadClassification classification =
	    classify_workload(make_workload_classification_context(profile, 1u));
	return estimate_workload_cost(profile, classification);
}

WorkloadExecutionRequest make_request()
{
	WorkloadExecutionRequest request;
	request.workload = "synthetic.data_parallel";
	request.backend = "prefer_cuda";
	request.input_bytes = 64u;
	request.output_bytes = 32u;
	request.launch_count = 1u;
	request.block_count = 2u;
	request.thread_count = 4u;
	request.execution_steps = 10u;
	return request;
}

WorkloadExecutionPlan make_plan(const WorkloadExecutionRequest& request)
{
	return BoundedWorkloadExecutionAdapter(16u, 1000u).plan(request);
}

CudaResultComparison make_comparison(const WorkloadExecutionRequest& request)
{
	CudaResultComparison comparison;
	comparison.valid = true;
	comparison.match = true;
	comparison.workload = request.workload;
	comparison.program_digest = kQueueProgramDigest;
	comparison.steps = 20u;
	comparison.signal = 0u;
	return comparison;
}

WorkloadQueueItem make_item(std::uint64_t sequence, std::uint64_t stream)
{
	const WorkloadExecutionRequest request = make_request();
	return make_workload_queue_item(sequence, stream, request, make_plan(request),
	                                make_comparison(request), make_estimate(), {1u, 2u});
}

WorkloadQueueContext make_context(std::size_t item_count = 4u,
                                  std::uint64_t stream_count = 2u,
                                  std::uint64_t max_batch_size = 2u)
{
	std::vector<WorkloadQueueItem> items;
	items.reserve(item_count);
	for (std::size_t i = 0; i < item_count; ++i)
	{
		items.push_back(make_item(static_cast<std::uint64_t>(i) + 1u,
		                          static_cast<std::uint64_t>(i % stream_count) + 1u));
	}
	return make_workload_queue_context(items, make_io(), max_batch_size, stream_count);
}

}

TEST(WorkloadExecutionQueue, BuildsBatchesAcrossStreams)
{
	const WorkloadQueueContext context = make_context();
	const WorkloadQueueState state = schedule_workload_execution_queue(context);
	EXPECT_TRUE(workload_queue_context_valid(context));
	EXPECT_TRUE(state.valid);
	EXPECT_EQ(state.decision, WorkloadQueueDecision::accept_work);
	EXPECT_EQ(state.queued_items, 4u);
	EXPECT_EQ(state.submitted_items, 4u);
	EXPECT_EQ(state.completed_items, 0u);
	EXPECT_EQ(state.batch_count, 2u);
	EXPECT_EQ(state.stream_count, 2u);
	EXPECT_EQ(state.work_units, 100u);
	ASSERT_EQ(state.batches.size(), 2u);
	EXPECT_EQ(state.batches[0].id, 1u);
	EXPECT_EQ(state.batches[0].stream, 1u);
	EXPECT_EQ(state.batches[0].items, (std::vector<std::uint64_t>{1u, 3u}));
	EXPECT_EQ(state.batches[0].work_units, 50u);
	EXPECT_EQ(state.batches[1].id, 2u);
	EXPECT_EQ(state.batches[1].stream, 2u);
	EXPECT_EQ(state.batches[1].items, (std::vector<std::uint64_t>{2u, 4u}));
	EXPECT_EQ(state.batches[1].work_units, 50u);
}

TEST(WorkloadExecutionQueue, TracksAsynchronousCompletionInOrder)
{
	const WorkloadQueueState scheduled = schedule_workload_execution_queue(make_context());
	const WorkloadQueueState partial = advance_workload_queue_completion(scheduled, 2u);
	EXPECT_EQ(partial.completed_items, 2u);
	EXPECT_EQ(partial.completions.size(), 4u);
	EXPECT_EQ(partial.completions[0], WorkloadQueueCompletion::completed);
	EXPECT_EQ(partial.completions[1], WorkloadQueueCompletion::completed);
	EXPECT_EQ(partial.completions[2], WorkloadQueueCompletion::submitted);
	EXPECT_EQ(partial.completions[3], WorkloadQueueCompletion::submitted);
	EXPECT_EQ(advance_workload_queue_completion(partial, 99u), partial);

	const WorkloadQueueState complete = advance_workload_queue_completion(partial, 2u);
	EXPECT_EQ(complete.completed_items, 4u);
	for (const WorkloadQueueCompletion completion : complete.completions)
	{
		EXPECT_EQ(completion, WorkloadQueueCompletion::completed);
	}
}

TEST(WorkloadExecutionQueue, ReusesPersistentBuffersAndCountsSavedTransfers)
{
	const WorkloadQueueState single = schedule_workload_execution_queue(make_context(1u, 1u));
	EXPECT_EQ(single.persistent_buffers, 2u);
	EXPECT_EQ(single.reused_buffers, 0u);
	EXPECT_EQ(single.saved_transfer_units, 0u);
	EXPECT_EQ(single.work_units, 25u);

	const WorkloadQueueState repeated = schedule_workload_execution_queue(make_context(3u, 1u));
	EXPECT_EQ(repeated.persistent_buffers, 2u);
	EXPECT_EQ(repeated.reused_buffers, 4u);
	EXPECT_EQ(repeated.saved_transfer_units, 4u);
	EXPECT_EQ(repeated.work_units, 75u);
}

TEST(WorkloadExecutionQueue, RejectsInvalidOrUnsafeQueueInputs)
{
	WorkloadQueueContext invalid = make_context();
	invalid.max_batch_size = 0u;
	EXPECT_EQ(schedule_workload_execution_queue(invalid).decision,
	          WorkloadQueueDecision::reject_invalid_context);

	WorkloadQueueContext missing = make_context();
	missing.items[0].comparison.valid = false;
	EXPECT_EQ(schedule_workload_execution_queue(missing).decision,
	          WorkloadQueueDecision::reject_missing_correctness);

	WorkloadQueueContext mismatch = make_context();
	mismatch.items[0].comparison.match = false;
	EXPECT_EQ(schedule_workload_execution_queue(mismatch).decision,
	          WorkloadQueueDecision::reject_result_mismatch);

	WorkloadQueueContext not_eligible = make_context();
	not_eligible.items[0].estimate.decision = WorkloadCostDecision::reject_no_benefit;
	EXPECT_EQ(schedule_workload_execution_queue(not_eligible).decision,
	          WorkloadQueueDecision::reject_not_eligible);

	WorkloadQueueContext bad_buffers = make_context();
	bad_buffers.items[0].persistent_buffers.push_back(99u);
	EXPECT_FALSE(workload_queue_context_valid(bad_buffers));
	EXPECT_EQ(schedule_workload_execution_queue(bad_buffers).decision,
	          WorkloadQueueDecision::reject_invalid_context);
}

TEST(WorkloadExecutionQueue, JsonIsStableAndTimingFree)
{
	const WorkloadQueueState state = schedule_workload_execution_queue(make_context());
	const std::string json = to_workload_execution_queue_json(state);
	EXPECT_EQ(json, to_workload_execution_queue_json(state));
	EXPECT_EQ(json, to_workload_execution_queue_json(
	                    schedule_workload_execution_queue(make_context())));

	const char* expected[] = {
	    "\"schema\":1",
	    "\"valid\":true",
	    "\"decision\":\"accept_work\"",
	    "\"queued_items\":4",
	    "\"submitted_items\":4",
	    "\"completed_items\":0",
	    "\"batch_count\":2",
	    "\"stream_count\":2",
	    "\"persistent_buffers\":2",
	    "\"reused_buffers\":6",
	    "\"saved_transfer_units\":6",
	    "\"work_units\":100",
	    "\"items\":[1,3]",
	    "\"completions\":[\"submitted\",\"submitted\",\"submitted\",\"submitted\"]",
	};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}

	const char* forbidden[] = {
	    "\"time\"", "\"ns\"",       "\"us\"",        "\"ms\"",  "\"hz\"",
	    "\"fps\"",  "\"gpu\"",      "\"cuda_runtime\"", "\"latency\"", "\"speedup\"",
	    "\"utilization\"", "\"wall\"",
	};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
