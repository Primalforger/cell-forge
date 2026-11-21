#include "../../src/accelerator/queue/workload_residency_tracker.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

using namespace cellforge;

namespace {

constexpr std::uint64_t kResidencyProgramDigest = 0x9e3779b97f4a7c15ull;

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
	    make_workload_profile("synthetic.data_parallel", kResidencyProgramDigest, 100u, 20u, 60u, 2u,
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

WorkloadQueueItem make_item(std::uint64_t sequence, const std::vector<std::uint64_t>& buffers)
{
	const WorkloadExecutionRequest request = make_request();
	CudaResultComparison comparison;
	comparison.valid = true;
	comparison.match = true;
	comparison.workload = request.workload;
	comparison.program_digest = kResidencyProgramDigest;
	comparison.steps = 20u;
	comparison.signal = 0u;
	return make_workload_queue_item(sequence, 1u, request,
	                                BoundedWorkloadExecutionAdapter(16u, 1000u).plan(request),
	                                comparison, make_estimate(), buffers);
}

WorkloadQueueContext make_context(const std::vector<std::vector<std::uint64_t>>& buffers)
{
	std::vector<WorkloadQueueItem> items;
	items.reserve(buffers.size());
	for (std::size_t i = 0; i < buffers.size(); ++i)
	{
		items.push_back(make_item(static_cast<std::uint64_t>(i) + 1u, buffers[i]));
	}
	return make_workload_queue_context(items, make_io(), 4u, 1u);
}

}

TEST(WorkloadResidencyTracker, RetainsResidentBuffersAcrossConsecutiveWorkloads)
{
	const WorkloadQueueContext context =
	    make_context({{1u, 2u}, {1u, 2u}, {1u, 2u}});
	const WorkloadQueueState queue = schedule_workload_execution_queue(context);
	const WorkloadResidencyState state = track_workload_residency(context, queue, 2u);

	EXPECT_TRUE(queue.valid);
	EXPECT_TRUE(state.valid);
	EXPECT_EQ(state.decision, WorkloadResidencyDecision::track_buffers);
	EXPECT_EQ(state.capacity, 2u);
	EXPECT_EQ(state.tracked_items, 3u);
	EXPECT_EQ(state.transferred_buffers, 2u);
	EXPECT_EQ(state.retained_buffers, 4u);
	EXPECT_EQ(state.evicted_buffers, 0u);
	EXPECT_EQ(state.transferred_bytes, 96u);
	EXPECT_EQ(state.avoided_bytes, 192u);
	EXPECT_EQ(state.peak_resident_buffers, 2u);
	ASSERT_EQ(state.entries.size(), 2u);
	EXPECT_EQ(state.entries[0], (WorkloadResidencyEntry{1u, 64u, 3u, 3u}));
	EXPECT_EQ(state.entries[1], (WorkloadResidencyEntry{2u, 32u, 3u, 3u}));
	ASSERT_EQ(state.steps.size(), 3u);
	EXPECT_EQ(state.steps[0].retained_buffers, 0u);
	EXPECT_EQ(state.steps[1].retained_buffers, 2u);
	EXPECT_EQ(state.steps[2].retained_buffers, 2u);
	EXPECT_EQ(state.steps[2].avoided_bytes, 96u);
}

TEST(WorkloadResidencyTracker, EvictsLeastRecentlyUsedBufferAtCapacity)
{
	const WorkloadQueueContext context = make_context({{1u}, {2u}, {1u}});
	const WorkloadQueueState queue = schedule_workload_execution_queue(context);
	const WorkloadResidencyState state = track_workload_residency(context, queue, 1u);

	EXPECT_TRUE(state.valid);
	EXPECT_EQ(state.transferred_buffers, 3u);
	EXPECT_EQ(state.retained_buffers, 0u);
	EXPECT_EQ(state.evicted_buffers, 2u);
	EXPECT_EQ(state.transferred_bytes, 160u);
	EXPECT_EQ(state.avoided_bytes, 0u);
	EXPECT_EQ(state.peak_resident_buffers, 1u);
	ASSERT_EQ(state.entries.size(), 1u);
	EXPECT_EQ(state.entries[0], (WorkloadResidencyEntry{1u, 64u, 3u, 1u}));
	ASSERT_EQ(state.steps.size(), 3u);
	EXPECT_EQ(state.steps[0].evicted_buffers, 0u);
	EXPECT_EQ(state.steps[1].evicted_buffers, 1u);
	EXPECT_EQ(state.steps[2].evicted_buffers, 1u);
}

TEST(WorkloadResidencyTracker, SkipsDuplicateBufferRequestsWithinOneWorkload)
{
	const WorkloadQueueContext context = make_context({{1u, 1u, 2u, 2u}});
	const WorkloadQueueState queue = schedule_workload_execution_queue(context);
	const WorkloadResidencyState state = track_workload_residency(context, queue, 2u);

	EXPECT_TRUE(state.valid);
	EXPECT_EQ(state.tracked_items, 1u);
	EXPECT_EQ(state.transferred_buffers, 2u);
	EXPECT_EQ(state.retained_buffers, 0u);
	EXPECT_EQ(state.transferred_bytes, 96u);
	EXPECT_EQ(state.avoided_bytes, 0u);
	ASSERT_EQ(state.steps.size(), 1u);
	EXPECT_EQ(state.steps[0].requested_buffers, 4u);
	EXPECT_EQ(state.steps[0].resident_buffers, 2u);
	EXPECT_EQ(state.steps[0].transferred_buffers, 2u);
}

TEST(WorkloadResidencyTracker, RejectsInvalidQueueAndCapacity)
{
	const WorkloadQueueContext context = make_context({{1u, 2u}});
	const WorkloadQueueState queue = schedule_workload_execution_queue(context);
	const WorkloadQueueState invalid_queue;

	EXPECT_EQ(track_workload_residency(context, invalid_queue, 2u).decision,
	          WorkloadResidencyDecision::reject_invalid_queue);
	EXPECT_EQ(track_workload_residency(context, queue, 0u).decision,
	          WorkloadResidencyDecision::reject_invalid_capacity);
	EXPECT_EQ(track_workload_residency(context, queue, kWorkloadResidencyMaxBuffers + 1u).decision,
	          WorkloadResidencyDecision::reject_invalid_capacity);
	EXPECT_TRUE(track_workload_residency(context, queue, 2u).valid);
}

TEST(WorkloadResidencyTracker, JsonIsStableAndTimingFree)
{
	const WorkloadQueueContext context = make_context({{1u, 2u}, {1u, 2u}, {1u, 2u}});
	const WorkloadQueueState queue = schedule_workload_execution_queue(context);
	const WorkloadResidencyState state = track_workload_residency(context, queue, 2u);
	const std::string json = to_workload_residency_json(state);
	EXPECT_EQ(json, to_workload_residency_json(state));

	const std::vector<const char*> expected = {
	    "\"decision\":\"track_buffers\"", "\"tracked_items\":3", "\"transferred_buffers\":2",
	    "\"retained_buffers\":4",         "\"avoided_bytes\":192",
	    "\"peak_resident_buffers\":2"};
	for (const char* token : expected)
	{
		EXPECT_NE(json.find(token), std::string::npos) << token;
	}
	const std::vector<const char*> forbidden = {"gpu",     "time",  "clock",  "chrono",
	                                             "latency", "speedup", "fps", "hz", "utilization"};
	for (const char* token : forbidden)
	{
		EXPECT_EQ(json.find(token), std::string::npos) << token;
	}
}
