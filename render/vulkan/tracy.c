#ifdef TRACY_ENABLE
#include <wlr/render/tracy.h>

#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <tracy/TracyC.h>
#include <wlr/render/vulkan.h>
#include <wlr/util/log.h>

#include "render/vulkan.h"

/* Same role as the GLES2 queue: room for several frames of nested zones, so
 * that the readback that never waits for the GPU still finds a free slot. At
 * roughly ten zones per frame this is a few hundred frames of headroom, and
 * Tracy query IDs are 16-bit anyway. */
#define TRACY_VK_QUERY_QUEUE_LEN (8 * 1024)

static atomic_int tracy_vk_context_id_counter = 0;

/* Zones are recorded for a connected profiler. WLR_TRACY_GPU_ZONES=1 records
 * them anyway, with no client attached: the commands still go into the command
 * buffer and the timestamps are still read back, so a driver or a validation
 * layer run exercises the path without the Tracy GUI. */
static bool tracy_vk_zones_enabled(void) {
	if (TracyCIsConnected) {
		return true;
	}
	const char *env = getenv("WLR_TRACY_GPU_ZONES");
	return env != NULL && strcmp(env, "0") != 0;
}

struct wlr_vk_tracy_data {
	struct wlr_vk_renderer *renderer;
	int context_id;
	VkQueryPool pool;
	// Timestamps are reported in the device's ticks, with the period the
	// physical device reports - the same convention Tracy uses for Vulkan
	float period;
	uint32_t head;
	uint32_t tail;
	// Queries [tail, submitted) belong to command buffers the queue has been
	// given. Anything past it is still being recorded: polling it would read a
	// query whose reset has not run on the device yet, which the validation
	// layer reports as "query not reset"
	uint32_t submitted;
};

/* Free slots, keeping one empty to tell head and tail apart */
static inline uint32_t tracy_vk_ring_free(struct wlr_vk_tracy_data *data) {
	return (data->tail + TRACY_VK_QUERY_QUEUE_LEN - data->head - 1) %
		TRACY_VK_QUERY_QUEUE_LEN;
}

/* Takes the next query of the ring and records a timestamp on the command
 * buffer, so the value is written where it belongs in the command stream. The
 * query is reset on its own, right before the write: a reset of the whole pool
 * from a second command buffer would clobber queries a submission still in
 * flight has not finished. Timestamp writes are only legal outside a render
 * pass, which is where the effects' zones are recorded (fx_draw() opens and
 * closes its own pass around every step). */
static unsigned int tracy_vk_write_timestamp(struct wlr_vk_tracy_data *data,
		VkCommandBuffer cb, VkPipelineStageFlagBits stage) {
	const unsigned int id = data->head;
	data->head = (data->head + 1) % TRACY_VK_QUERY_QUEUE_LEN;

	vkCmdResetQueryPool(cb, data->pool, id, 1);
	vkCmdWriteTimestamp(cb, stage, data->pool, id);
	return id;
}

void wlr_vk_tracy_gpu_zone_begin(struct tracy_gpu_zone_context *zone,
		struct wlr_vk_renderer *renderer, struct wlr_vk_render_pass *pass,
		const char *name) {
	zone->active = false;
	zone->data = NULL;

	struct wlr_vk_tracy_data *data = renderer->tracy;
	// A zone needs a timestamp at each end, so it only starts when both fit:
	// unlike the readback path, dropping just the end would leave Tracy with an
	// open zone it can never close
	if (data == NULL || !tracy_vk_zones_enabled() ||
			tracy_vk_ring_free(data) < 2) {
		return;
	}

	// The beginning is timestamped as early as the device can write it: a
	// BOTTOM_OF_PIPE timestamp here would wait for everything recorded before
	// the zone to drain and charge that time to this zone's head
	const unsigned int query = tracy_vk_write_timestamp(data,
		pass->command_buffer->vk, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);

	const uint64_t srcloc = ___tracy_alloc_srcloc_name(__LINE__, __FILE__,
		strlen(__FILE__), __func__, strlen(__func__), name, strlen(name), 0);

	const struct ___tracy_gpu_zone_begin_data begin_data = {
		.context = data->context_id,
		.queryId = (uint16_t)query,
		.srcloc = srcloc,
	};
	___tracy_emit_gpu_zone_begin_alloc(begin_data);

	zone->active = true;
	zone->data = data;
}

void wlr_vk_tracy_gpu_zone_end(struct tracy_gpu_zone_context *zone,
		struct wlr_vk_render_pass *pass) {
	if (zone == NULL || !zone->active) {
		return;
	}

	struct wlr_vk_tracy_data *data = zone->data;
	zone->active = false;
	zone->data = NULL;

	// The slot was reserved by the begin, see tracy_vk_ring_free(). The end goes
	// into the command buffer that recorded the beginning: a zone that spans
	// passes would be a bug in the caller. It waits for the work, so the duration
	// covers the commands the zone recorded, not the moment they were queued.
	const unsigned int query = tracy_vk_write_timestamp(data,
		pass->command_buffer->vk, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);

	const struct ___tracy_gpu_zone_end_data end_data = {
		.context = data->context_id,
		.queryId = (uint16_t)query,
	};
	___tracy_emit_gpu_zone_end(end_data);
}

/* The inside-a-render-pass variant: the two queries are picked and reset here,
 * while the render pass is closed (vkCmdResetQueryPool is only legal outside a
 * render pass), and start() / end_reserved() write the timestamps inside the
 * pass that follows. */
void wlr_vk_tracy_gpu_zone_reserve(struct tracy_gpu_zone_context *zone,
		struct wlr_vk_renderer *renderer, struct wlr_vk_render_pass *pass,
		const char *name) {
	zone->active = false;
	zone->data = NULL;
	zone->reserved = false;
	zone->reserved_query = 0;

	struct wlr_vk_tracy_data *data = renderer->tracy;
	if (data == NULL || !tracy_vk_zones_enabled() ||
			tracy_vk_ring_free(data) < 2) {
		return;
	}

	const unsigned int first = data->head;
	const unsigned int second = (data->head + 1) % TRACY_VK_QUERY_QUEUE_LEN;
	data->head = (data->head + 2) % TRACY_VK_QUERY_QUEUE_LEN;

	VkCommandBuffer cb = pass->command_buffer->vk;
	vkCmdResetQueryPool(cb, data->pool, first, 1);
	vkCmdResetQueryPool(cb, data->pool, second, 1);

	const uint64_t srcloc = ___tracy_alloc_srcloc_name(__LINE__, __FILE__,
		strlen(__FILE__), __func__, strlen(__func__), name, strlen(name), 0);
	const struct ___tracy_gpu_zone_begin_data begin_data = {
		.context = data->context_id,
		.queryId = (uint16_t)first,
		.srcloc = srcloc,
	};
	___tracy_emit_gpu_zone_begin_alloc(begin_data);

	zone->active = true;
	zone->data = data;
	zone->reserved = true;
	zone->reserved_query = first;
}

void wlr_vk_tracy_gpu_zone_start(struct tracy_gpu_zone_context *zone,
		struct wlr_vk_render_pass *pass) {
	if (zone == NULL || !zone->active || !zone->reserved) {
		return;
	}
	struct wlr_vk_tracy_data *data = zone->data;
	vkCmdWriteTimestamp(pass->command_buffer->vk,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, data->pool,
		zone->reserved_query);
}

void wlr_vk_tracy_gpu_zone_end_reserved(struct tracy_gpu_zone_context *zone,
		struct wlr_vk_render_pass *pass) {
	if (zone == NULL || !zone->active || !zone->reserved) {
		return;
	}
	struct wlr_vk_tracy_data *data = zone->data;
	const unsigned int second =
		(zone->reserved_query + 1) % TRACY_VK_QUERY_QUEUE_LEN;

	vkCmdWriteTimestamp(pass->command_buffer->vk,
		VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, data->pool, second);
	const struct ___tracy_gpu_zone_end_data end_data = {
		.context = data->context_id,
		.queryId = (uint16_t)second,
	};
	___tracy_emit_gpu_zone_end(end_data);

	zone->active = false;
	zone->data = NULL;
	zone->reserved = false;
	zone->reserved_query = 0;
}

/* Called before every submission: hands Tracy the timestamps the GPU has
 * already finished. Nothing is waited for - the availability bit of the query
 * is checked instead, and a query that is still in flight keeps the walk at the
 * tail for the next frame. */
void wlr_vk_tracy_gpu_context_submitted(struct tracy_gpu_context *ctx) {
	if (ctx == NULL) {
		return;
	}
	struct wlr_vk_tracy_data *data = (struct wlr_vk_tracy_data *)ctx;
	data->submitted = data->head;
}

void wlr_vk_tracy_gpu_context_collect(struct tracy_gpu_context *ctx) {
	if (ctx == NULL) {
		return;
	}
	struct wlr_vk_tracy_data *data = (struct wlr_vk_tracy_data *)ctx;
	if (!tracy_vk_zones_enabled()) {
		return;
	}

	TRACY_ZONE_BEGIN(collect_ctx, "tracy_gpu_collect");

	while (data->tail != data->submitted) {
		uint64_t result[2] = { 0 };
		VkResult res = vkGetQueryPoolResults(data->renderer->dev->dev,
			data->pool, data->tail, 1, sizeof(result), result,
			sizeof(uint64_t),
			VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
		// VK_NOT_READY is the normal answer for the queries of the frame that
		// is being submitted right now
		if (res != VK_SUCCESS || result[1] == 0) {
			break;
		}

		const struct ___tracy_gpu_time_data time_data = {
			.context = data->context_id,
			.gpuTime = (int64_t)result[0],
			.queryId = (uint16_t)data->tail,
		};
		___tracy_emit_gpu_time(time_data);

		data->tail = (data->tail + 1) % TRACY_VK_QUERY_QUEUE_LEN;
	}

	TRACY_ZONE_END(collect_ctx);
}

/* Reads "now" on the device's timestamp counter: an empty command buffer with
 * a single timestamp, submitted and waited for. This runs once, when the
 * renderer is created, so the wait is not in any frame. */
static bool tracy_vk_read_gpu_time(struct wlr_vk_device *dev, int64_t *gpu_time) {
	bool ok = false;
	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandBuffer cb = VK_NULL_HANDLE;
	VkQueryPool queries = VK_NULL_HANDLE;
	VkFence fence = VK_NULL_HANDLE;

	const VkCommandPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
		.queueFamilyIndex = dev->queue_family,
	};
	if (vkCreateCommandPool(dev->dev, &pool_info, NULL, &pool) != VK_SUCCESS) {
		goto out;
	}

	const VkCommandBufferAllocateInfo cb_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		.commandPool = pool,
		.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
		.commandBufferCount = 1,
	};
	if (vkAllocateCommandBuffers(dev->dev, &cb_info, &cb) != VK_SUCCESS) {
		goto out;
	}

	const VkQueryPoolCreateInfo query_info = {
		.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
		.queryType = VK_QUERY_TYPE_TIMESTAMP,
		.queryCount = 1,
	};
	if (vkCreateQueryPool(dev->dev, &query_info, NULL, &queries) != VK_SUCCESS) {
		goto out;
	}

	const VkCommandBufferBeginInfo begin = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
		.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
	};
	if (vkBeginCommandBuffer(cb, &begin) != VK_SUCCESS) {
		goto out;
	}
	vkCmdResetQueryPool(cb, queries, 0, 1);
	vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, 0);
	if (vkEndCommandBuffer(cb) != VK_SUCCESS) {
		goto out;
	}

	const VkFenceCreateInfo fence_info = {
		.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
	};
	if (vkCreateFence(dev->dev, &fence_info, NULL, &fence) != VK_SUCCESS) {
		goto out;
	}

	const VkSubmitInfo submit = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.commandBufferCount = 1,
		.pCommandBuffers = &cb,
	};
	if (vkQueueSubmit(dev->queue, 1, &submit, fence) != VK_SUCCESS) {
		goto out;
	}
	if (vkWaitForFences(dev->dev, 1, &fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
		goto out;
	}

	uint64_t value = 0;
	if (vkGetQueryPoolResults(dev->dev, queries, 0, 1, sizeof(value), &value,
			sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
		goto out;
	}

	*gpu_time = (int64_t)value;
	ok = true;

out:
	if (fence != VK_NULL_HANDLE) {
		vkDestroyFence(dev->dev, fence, NULL);
	}
	if (cb != VK_NULL_HANDLE) {
		vkFreeCommandBuffers(dev->dev, pool, 1, &cb);
	}
	if (queries != VK_NULL_HANDLE) {
		vkDestroyQueryPool(dev->dev, queries, NULL);
	}
	if (pool != VK_NULL_HANDLE) {
		vkDestroyCommandPool(dev->dev, pool, NULL);
	}
	return ok;
}

struct tracy_gpu_context *wlr_vk_tracy_gpu_context_new(
		struct wlr_vk_renderer *renderer) {
	struct wlr_vk_device *dev = renderer->dev;
	if (dev == NULL || dev->timestamp_valid_bits == 0 || dev->timestamp_period <= 0) {
		// The numbers, not just "unavailable": a driver that reports a period of
		// 0 or no valid bits is the whole reason there are no GPU zones, and the
		// reader of a trace with an empty GPU track has no other way to see it
		wlr_log(WLR_INFO, "Tracy: GPU zones disabled by the device "
			"(timestampValidBits=%u, timestampPeriod=%f)",
			dev == NULL ? 0 : dev->timestamp_valid_bits,
			dev == NULL ? 0 : dev->timestamp_period);
		return NULL;
	}

	struct wlr_vk_tracy_data *data = calloc(1, sizeof(*data));
	if (data == NULL) {
		wlr_log_errno(WLR_ERROR, "Tracy: allocation failed");
		return NULL;
	}

	data->renderer = renderer;
	data->period = dev->timestamp_period;
	data->context_id = atomic_fetch_add(&tracy_vk_context_id_counter, 1);

	VkQueryPoolCreateInfo pool_info = {
		.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
		.queryType = VK_QUERY_TYPE_TIMESTAMP,
		.queryCount = TRACY_VK_QUERY_QUEUE_LEN,
	};
	VkResult res = vkCreateQueryPool(dev->dev, &pool_info, NULL, &data->pool);
	if (res != VK_SUCCESS) {
		wlr_vk_error("vkCreateQueryPool", res);
		free(data);
		return NULL;
	}

	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(dev->phdev, &props);

	// The base of the GPU timeline has to be the device's own counter, read from
	// the device: the GPU clock and CLOCK_MONOTONIC share no origin, so a value
	// derived from the CPU clock puts every zone at a time the device never
	// had, outside the frame it was recorded in. A trace like that keeps the
	// timestamps and exports no zones at all, which is how this was found.
	int64_t gpu_time = 0;
	if (!tracy_vk_read_gpu_time(dev, &gpu_time)) {
		wlr_log(WLR_INFO, "Tracy: cannot read the GPU clock, zones disabled");
		vkDestroyQueryPool(dev->dev, data->pool, NULL);
		free(data);
		return NULL;
	}

	const struct ___tracy_gpu_new_context_data new_ctx = {
		.context = data->context_id,
		.gpuTime = gpu_time,
		.period = data->period,
		.flags = 0,
		.type = 1, /* GpuContextType::Vulkan */
	};
	___tracy_emit_gpu_new_context(new_ctx);

	const char *prefix = "Vulkan Renderer: ";
	size_t name_len = strlen(prefix) + strlen(props.deviceName) + 1;
	char *ctx_name = malloc(name_len);
	if (ctx_name != NULL) {
		snprintf(ctx_name, name_len, "%s%s", prefix, props.deviceName);
		const struct ___tracy_gpu_context_name_data name_data = {
			.context = data->context_id,
			.name = ctx_name,
			.len = strlen(ctx_name),
		};
		___tracy_emit_gpu_context_name(name_data);
		free(ctx_name);
	}

	wlr_log(WLR_INFO, "Tracy: GPU zones enabled for %s", props.deviceName);
	return (struct tracy_gpu_context *)data;
}

void wlr_vk_tracy_gpu_context_destroy(struct tracy_gpu_context *ctx) {
	if (ctx == NULL) {
		return;
	}
	struct wlr_vk_tracy_data *data = (struct wlr_vk_tracy_data *)ctx;
	struct wlr_vk_renderer *renderer = data->renderer;

	// vulkan_destroy() waits for the device before this, so the timestamps of
	// the last frames are there to be drained: without it the end of the trace
	// would be missing, and a short run could show no GPU activity at all
	wlr_vk_tracy_gpu_context_collect(ctx);

	if (renderer != NULL && renderer->dev != NULL) {
		vkDestroyQueryPool(renderer->dev->dev, data->pool, NULL);
	}
	free(data);
}
#endif
