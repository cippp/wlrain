#include <stdlib.h>

#include <wlr/types/wlr_output.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>

static struct wlr_frame_stats *
frame_stats_of(struct wlr_addon *addon) {
	struct wlr_frame_stats *stats;
	return wl_container_of(addon, stats, addon);
}

static void frame_stats_handle_destroy(struct wlr_addon *addon) {
	struct wlr_frame_stats *stats = frame_stats_of(addon);
	wlr_addon_finish(addon);
	free(stats);
}

static const struct wlr_addon_interface frame_stats_addon_impl = {
	.name = "wlr_frame_stats",
	.destroy = frame_stats_handle_destroy,
};

struct wlr_frame_stats *wlr_output_frame_stats(struct wlr_output *output) {
	struct wlr_addon *addon =
		wlr_addon_find(&output->addons, output, &frame_stats_addon_impl);
	if (addon != NULL) {
		return frame_stats_of(addon);
	}

	struct wlr_frame_stats *stats = calloc(1, sizeof(*stats));
	if (stats == NULL) {
		wlr_log_errno(WLR_ERROR, "Allocation failed");
		return NULL;
	}
	wlr_addon_init(&stats->addon, &output->addons, output,
		&frame_stats_addon_impl);
	return stats;
}
