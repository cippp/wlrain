#ifdef TRACY_ENABLE
#include <wlr/render/tracy.h>

#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <tracy/TracyC.h>
#include <wlr/util/log.h>

#include "render/egl.h"
#include "render/gles2.h"

/* Enough queries for several frames of nested zones; Tracy query IDs are
 * 16-bit, so this is also the hard upper bound. */
#define TRACY_GPU_QUERY_QUEUE_LEN (64 * 1024)

static atomic_int tracy_gpu_context_id_counter = 0;

struct wlr_gles2_tracy_data {
	struct wlr_gles2_renderer *renderer;
	int context_id;
	GLuint queries[TRACY_GPU_QUERY_QUEUE_LEN];
	uint32_t head;
	uint32_t tail;
};

static inline unsigned int
tracy_gpu_next_query_index(struct wlr_gles2_tracy_data *data)
{
	const unsigned int id = data->head;
	data->head = (data->head + 1) % TRACY_GPU_QUERY_QUEUE_LEN;
	return id;
}

void wlr_gles2_tracy_gpu_zone_begin(struct tracy_gpu_zone_context *zone,
		struct wlr_gles2_renderer *renderer, const char *name) {
	zone->active = false;
	zone->data = NULL;

	struct wlr_gles2_tracy_data *data = renderer->tracy;
	if (data == NULL || !TracyCIsConnected) {
		return;
	}

	const unsigned int query = tracy_gpu_next_query_index(data);
	renderer->procs.glQueryCounterEXT(data->queries[query],
		GL_TIMESTAMP_EXT);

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

void wlr_gles2_tracy_gpu_zone_end(struct tracy_gpu_zone_context *zone) {
	if (zone == NULL || !zone->active) {
		return;
	}

	struct wlr_gles2_tracy_data *data = zone->data;
	zone->active = false;
	zone->data = NULL;

	const unsigned int query = tracy_gpu_next_query_index(data);
	data->renderer->procs.glQueryCounterEXT(data->queries[query],
		GL_TIMESTAMP_EXT);

	const struct ___tracy_gpu_zone_end_data end_data = {
		.context = data->context_id,
		.queryId = (uint16_t)query,
	};
	___tracy_emit_gpu_zone_end(end_data);
}

struct tracy_gpu_context *wlr_gles2_tracy_gpu_context_new(
		struct wlr_gles2_renderer *renderer) {
	if (!renderer->exts.EXT_disjoint_timer_query ||
			renderer->procs.glGenQueriesEXT == NULL ||
			renderer->procs.glDeleteQueriesEXT == NULL ||
			renderer->procs.glQueryCounterEXT == NULL ||
			renderer->procs.glGetQueryObjectivEXT == NULL ||
			renderer->procs.glGetQueryObjectui64vEXT == NULL ||
			renderer->procs.glGetInteger64vEXT == NULL) {
		wlr_log(WLR_INFO, "Tracy: EXT_disjoint_timer_query unavailable, "
			"GPU zones disabled");
		return NULL;
	}

	struct wlr_gles2_tracy_data *data = calloc(1, sizeof(*data));
	if (data == NULL) {
		wlr_log_errno(WLR_ERROR, "Tracy: allocation failed");
		return NULL;
	}

	data->renderer = renderer;
	data->context_id = atomic_fetch_add(&tracy_gpu_context_id_counter, 1);

	struct wlr_egl_context prev_ctx;
	if (!wlr_egl_make_current(renderer->egl, &prev_ctx)) {
		wlr_log(WLR_ERROR, "Tracy: failed to make the EGL context current");
		free(data);
		return NULL;
	}
	renderer->procs.glGenQueriesEXT(TRACY_GPU_QUERY_QUEUE_LEN, data->queries);

	GLint64 gl_gpu_time = 0;
	renderer->procs.glGetInteger64vEXT(GL_TIMESTAMP_EXT, &gl_gpu_time);

	const char *gl_renderer = (const char *)glGetString(GL_RENDERER);
	if (gl_renderer == NULL) {
		gl_renderer = "unknown";
	}
	wlr_egl_restore_context(&prev_ctx);

	/* GL_TIMESTAMP is expressed in nanoseconds. */
	const struct ___tracy_gpu_new_context_data new_ctx = {
		.context = data->context_id,
		.gpuTime = gl_gpu_time,
		.period = 1.0f,
		.flags = 0,
		.type = 1, /* GpuContextType::OpenGl */
	};
	___tracy_emit_gpu_new_context(new_ctx);

	const char *prefix = "GLES2 Renderer: ";
	size_t name_len = strlen(prefix) + strlen(gl_renderer) + 1;
	char *ctx_name = malloc(name_len);
	if (ctx_name != NULL) {
		snprintf(ctx_name, name_len, "%s%s", prefix, gl_renderer);
		const struct ___tracy_gpu_context_name_data name_data = {
			.context = data->context_id,
			.name = ctx_name,
			.len = strlen(ctx_name),
		};
		___tracy_emit_gpu_context_name(name_data);
		free(ctx_name);
	}

	wlr_log(WLR_INFO, "Tracy: GPU zones enabled for %s", gl_renderer);
	return (struct tracy_gpu_context *)data;
}

void wlr_gles2_tracy_gpu_context_destroy(struct tracy_gpu_context *ctx) {
	if (ctx == NULL) {
		return;
	}
	struct wlr_gles2_tracy_data *data = (struct wlr_gles2_tracy_data *)ctx;
	struct wlr_gles2_renderer *renderer = data->renderer;
	if (renderer != NULL) {
		struct wlr_egl_context prev_ctx;
		if (wlr_egl_make_current(renderer->egl, &prev_ctx)) {
			renderer->procs.glDeleteQueriesEXT(TRACY_GPU_QUERY_QUEUE_LEN,
				data->queries);
			wlr_egl_restore_context(&prev_ctx);
		}
	}
	free(data);
}

void wlr_gles2_tracy_gpu_context_collect(struct tracy_gpu_context *ctx) {
	if (ctx == NULL) {
		return;
	}
	struct wlr_gles2_tracy_data *data = (struct wlr_gles2_tracy_data *)ctx;
	if (!TracyCIsConnected) {
		return;
	}

	TRACY_ZONE_BEGIN(collect_ctx, "tracy_gpu_collect");

	while (data->tail != data->head) {
		GLint available = GL_FALSE;
		data->renderer->procs.glGetQueryObjectivEXT(data->queries[data->tail],
			GL_QUERY_RESULT_AVAILABLE_EXT, &available);
		if (!available) {
			break;
		}

		GLuint64 time = 0;
		data->renderer->procs.glGetQueryObjectui64vEXT(data->queries[data->tail],
			GL_QUERY_RESULT_EXT, &time);

		const struct ___tracy_gpu_time_data time_data = {
			.context = data->context_id,
			.gpuTime = (int64_t)time,
			.queryId = (uint16_t)data->tail,
		};
		___tracy_emit_gpu_time(time_data);

		data->tail = (data->tail + 1) % TRACY_GPU_QUERY_QUEUE_LEN;
	}

	TRACY_ZONE_END(collect_ctx);
}
#endif /* TRACY_ENABLE */
