#ifndef WLR_RENDER_TRACY_H
#define WLR_RENDER_TRACY_H

/*
 * Tracy profiler integration for wlroots effects.
 *
 * Build with -Dtracy-profiler=true to activate. The option defines
 * -DTRACY_ENABLE and links the Tracy client (subprojects/tracy.wrap) into
 * libwlroots, so a compositor links against wlroots as usual: no LD_PRELOAD
 * and no unresolved Tracy symbols at runtime.
 *
 * When the option is disabled, every macro below expands to nothing and no
 * Tracy symbol is referenced.
 */

#include <stdbool.h>
#include <stdio.h>

#ifdef TRACY_ENABLE
#include <tracy/TracyC.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef TRACY_ENABLE
#define TRACY_ZONE_BEGIN(ctx, name) TracyCZoneN(ctx, name, true)
#define TRACY_ZONE_END(ctx) TracyCZoneEnd(ctx)
#define TRACY_ZONE_TEXT(ctx, txt, size) TracyCZoneText(ctx, txt, size)
#define TRACY_ZONE_COLOR(ctx, color) TracyCZoneColor(ctx, color)

#define TRACY_FRAME_MARK TracyCFrameMark

#define TRACY_MESSAGE(...)                                                 \
	do {                                                                   \
		if (TracyCIsConnected) {                                           \
			int len = snprintf(NULL, 0, __VA_ARGS__) + 1;                  \
			char str[len];                                                 \
			snprintf(str, len, __VA_ARGS__);                               \
			TracyCMessage(str, len);                                       \
		}                                                                  \
	} while (0)

/* GPU zones. A zone context is filled in by the renderer's *_zone_begin()
 * and consumed by *_zone_end(); it is only valid for the zone's lifetime. */
struct wlr_gles2_renderer;

struct tracy_gpu_zone_context {
	bool active;
	void *data;
#ifdef TRACY_ENABLE
	/* Set by wlr_vk_tracy_gpu_zone_reserve(): the query the begin wrote and
	 * the one the end will write, when the zone lives inside a render pass */
	bool reserved;
	unsigned int reserved_query;
#endif
};

struct tracy_gpu_context {
	int context_id;
};

struct wlr_vk_renderer;
struct wlr_vk_render_pass;

/* GLES2 GPU zones - EXT_disjoint_timer_query */
struct tracy_gpu_context *wlr_gles2_tracy_gpu_context_new(
	struct wlr_gles2_renderer *renderer);
void wlr_gles2_tracy_gpu_context_destroy(struct tracy_gpu_context *ctx);
void wlr_gles2_tracy_gpu_context_collect(struct tracy_gpu_context *ctx);
void wlr_gles2_tracy_gpu_zone_begin(struct tracy_gpu_zone_context *zone,
	struct wlr_gles2_renderer *renderer, const char *name);
void wlr_gles2_tracy_gpu_zone_end(struct tracy_gpu_zone_context *zone);

/* Vulkan GPU zones - a timestamp query pool, read back without waiting */
struct tracy_gpu_context *wlr_vk_tracy_gpu_context_new(
	struct wlr_vk_renderer *renderer);
void wlr_vk_tracy_gpu_context_destroy(struct tracy_gpu_context *ctx);
void wlr_vk_tracy_gpu_context_collect(struct tracy_gpu_context *ctx);
/* Tells the context that the zones recorded so far went to the queue, so their
 * timestamps may be polled; called after a successful submit. */
void wlr_vk_tracy_gpu_context_submitted(struct tracy_gpu_context *ctx);
/* The zone is timestamped on the pass' command buffer, so begin and end have to
 * be recorded outside a render pass (see render/vulkan/tracy.c). */
void wlr_vk_tracy_gpu_zone_begin(struct tracy_gpu_zone_context *zone,
	struct wlr_vk_renderer *renderer, struct wlr_vk_render_pass *pass,
	const char *name);
void wlr_vk_tracy_gpu_zone_end(struct tracy_gpu_zone_context *zone,
	struct wlr_vk_render_pass *pass);
/* A zone whose draw happens inside an already open render pass. The queries
 * must be reset outside a render pass, so reserve() is called while the pass
 * is suspended (it resets the two queries and announces the zone), then
 * start() and end_reserved() record the timestamps inside the pass. */
void wlr_vk_tracy_gpu_zone_reserve(struct tracy_gpu_zone_context *zone,
	struct wlr_vk_renderer *renderer, struct wlr_vk_render_pass *pass,
	const char *name);
void wlr_vk_tracy_gpu_zone_start(struct tracy_gpu_zone_context *zone,
	struct wlr_vk_render_pass *pass);
void wlr_vk_tracy_gpu_zone_end_reserved(struct tracy_gpu_zone_context *zone,
	struct wlr_vk_render_pass *pass);

#else /* TRACY_ENABLE */

#define TRACY_ZONE_BEGIN(ctx, name) do { } while (0)
#define TRACY_ZONE_END(ctx) do { } while (0)
#define TRACY_ZONE_TEXT(ctx, txt, size) do { } while (0)
#define TRACY_ZONE_COLOR(ctx, color) do { } while (0)
#define TRACY_FRAME_MARK do { } while (0)
#define TRACY_MESSAGE(...) do { } while (0)

/* The renderers create and collect their GPU context unconditionally; without
 * the profiler the calls cost nothing */
struct tracy_gpu_context;
struct tracy_gpu_zone_context;
struct wlr_vk_renderer;
struct wlr_vk_render_pass;
static inline struct tracy_gpu_context *wlr_vk_tracy_gpu_context_new(
		struct wlr_vk_renderer *renderer) {
	return NULL;
}
static inline void wlr_vk_tracy_gpu_context_destroy(
		struct tracy_gpu_context *ctx) { }
static inline void wlr_vk_tracy_gpu_context_collect(
		struct tracy_gpu_context *ctx) { }
static inline void wlr_vk_tracy_gpu_context_submitted(
		struct tracy_gpu_context *ctx) { }
static inline void wlr_vk_tracy_gpu_zone_begin(
		struct tracy_gpu_zone_context *zone, struct wlr_vk_renderer *renderer,
		struct wlr_vk_render_pass *pass, const char *name) { }
static inline void wlr_vk_tracy_gpu_zone_end(
		struct tracy_gpu_zone_context *zone, struct wlr_vk_render_pass *pass) { }
static inline void wlr_vk_tracy_gpu_zone_reserve(
		struct tracy_gpu_zone_context *zone, struct wlr_vk_renderer *renderer,
		struct wlr_vk_render_pass *pass, const char *name) { }
static inline void wlr_vk_tracy_gpu_zone_start(
		struct tracy_gpu_zone_context *zone, struct wlr_vk_render_pass *pass) { }
static inline void wlr_vk_tracy_gpu_zone_end_reserved(
		struct tracy_gpu_zone_context *zone, struct wlr_vk_render_pass *pass) { }

#endif /* TRACY_ENABLE */

#ifdef __cplusplus
}
#endif

#endif /* WLR_RENDER_TRACY_H */
