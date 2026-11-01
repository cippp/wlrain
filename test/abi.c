/*
 * The ABI probe: every field this fork shares with upstream has to sit at the
 * same offset. wlroots' rule for a fork is that new fields are appended, so the
 * expected table is a prefix of what this tree reports — an inserted field moves
 * everything after it and fails, an appended one does not.
 *
 * The expected file comes from the upstream headers, never from this tree:
 * generating it here would compare the fork with itself. After a rebase, from the
 * wlroots directory:
 *
 *   git worktree add --detach build/abi-main main
 *   cc -o build/abi-main-probe -DWLR_USE_UNSTABLE -DWLR_PRIVATE= \
 *      $(pkg-config --cflags pixman-1 wayland-server) \
 *      -I build/abi-main/include -I build/include -I build \
 *      -DABI_PROBE_HEADER='<wlr/types/wlr_scene.h>' test/abi.c
 *   build/abi-main-probe --dump > test/abi-expected.txt
 *   git worktree remove --force build/abi-main
 *
 * Usage: test-abi [--dump] [expected-file]
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include ABI_PROBE_HEADER

#define ENTRIES_MAX 256

struct entry {
	const char *name;
	size_t offset;
};

static struct entry entries[ENTRIES_MAX];
static size_t entry_count;

static void probe(const char *name, size_t offset) {
	if (entry_count >= ENTRIES_MAX) {
		fprintf(stderr, "abi: more than %d fields\n", ENTRIES_MAX);
		exit(2);
	}
	entries[entry_count++] = (struct entry){.name = name, .offset = offset};
}

#define OFF(s, f) probe(#s "." #f, offsetof(struct s, f))

int main(int argc, char **argv) {
	// The structs a compositor allocates itself, in the order the probe checks
	// them: a field inserted in any of these is a layout change.
	OFF(wlr_scene_node, type);
	OFF(wlr_scene_node, parent);
	OFF(wlr_scene_node, link);
	OFF(wlr_scene_node, enabled);
	OFF(wlr_scene_node, x);
	OFF(wlr_scene_node, y);
	OFF(wlr_scene_node, events);
	OFF(wlr_scene_node, data);
	OFF(wlr_scene_node, addons);
	OFF(wlr_scene_node, visible);

	OFF(wlr_scene_tree, node);
	OFF(wlr_scene_tree, children);

	OFF(wlr_scene_rect, node);
	OFF(wlr_scene_rect, width);
	OFF(wlr_scene_rect, height);
	OFF(wlr_scene_rect, color);

	OFF(wlr_scene_buffer, node);
	OFF(wlr_scene_buffer, buffer);
	OFF(wlr_scene_buffer, events);
	OFF(wlr_scene_buffer, point_accepts_input);
	OFF(wlr_scene_buffer, primary_output);
	OFF(wlr_scene_buffer, opacity);
	OFF(wlr_scene_buffer, filter_mode);
	OFF(wlr_scene_buffer, src_box);
	OFF(wlr_scene_buffer, dst_width);
	OFF(wlr_scene_buffer, dst_height);
	OFF(wlr_scene_buffer, transform);
	OFF(wlr_scene_buffer, opaque_region);
	OFF(wlr_scene_buffer, transfer_function);
	OFF(wlr_scene_buffer, primaries);
	OFF(wlr_scene_buffer, color_encoding);
	OFF(wlr_scene_buffer, color_range);
	OFF(wlr_scene_buffer, active_outputs);
	OFF(wlr_scene_buffer, texture);
	OFF(wlr_scene_buffer, prev_feedback_options);
	OFF(wlr_scene_buffer, own_buffer);
	OFF(wlr_scene_buffer, buffer_width);
	OFF(wlr_scene_buffer, buffer_height);
	OFF(wlr_scene_buffer, buffer_is_opaque);
	OFF(wlr_scene_buffer, wait_timeline);
	OFF(wlr_scene_buffer, wait_point);
	OFF(wlr_scene_buffer, buffer_release);
	OFF(wlr_scene_buffer, renderer_destroy);
	OFF(wlr_scene_buffer, is_single_pixel_buffer);
	OFF(wlr_scene_buffer, single_pixel_buffer_color);

	OFF(wlr_scene_output, output);
	OFF(wlr_scene_output, link);
	OFF(wlr_scene_output, scene);
	OFF(wlr_scene_output, addon);
	OFF(wlr_scene_output, damage_ring);
	OFF(wlr_scene_output, x);
	OFF(wlr_scene_output, y);
	OFF(wlr_scene_output, events);
	OFF(wlr_scene_output, pending_commit_damage);
	OFF(wlr_scene_output, index);
	OFF(wlr_scene_output, dmabuf_feedback_debounce);
	OFF(wlr_scene_output, prev_scanout);
	OFF(wlr_scene_output, gamma_lut_changed);
	OFF(wlr_scene_output, gamma_lut);
	OFF(wlr_scene_output, gamma_lut_color_transform);
	OFF(wlr_scene_output, prev_gamma_lut_color_transform);
	OFF(wlr_scene_output, prev_supplied_color_transform);
	OFF(wlr_scene_output, combined_color_transform);
	OFF(wlr_scene_output, output_commit);
	OFF(wlr_scene_output, output_damage);
	OFF(wlr_scene_output, output_needs_frame);
	OFF(wlr_scene_output, damage_highlight_regions);
	OFF(wlr_scene_output, render_list);
	OFF(wlr_scene_output, in_timeline);
	OFF(wlr_scene_output, in_point);
	OFF(wlr_scene_output, out_timeline);
	OFF(wlr_scene_output, out_point);

	OFF(wlr_scene, tree);
	OFF(wlr_scene, outputs);
	OFF(wlr_scene, linux_dmabuf_v1);
	OFF(wlr_scene, gamma_control_manager_v1);
	OFF(wlr_scene, color_manager_v1);
	OFF(wlr_scene, restack_xwayland_surfaces);
	OFF(wlr_scene, linux_dmabuf_v1_destroy);
	OFF(wlr_scene, gamma_control_manager_v1_destroy);
	OFF(wlr_scene, gamma_control_manager_v1_set_gamma);
	OFF(wlr_scene, color_manager_v1_destroy);
	OFF(wlr_scene, debug_damage_option);
	OFF(wlr_scene, direct_scanout);
	OFF(wlr_scene, calculate_visibility);
	OFF(wlr_scene, highlight_transparent_region);

	bool dump = false;
	const char *expected_path = NULL;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--dump") == 0) {
			dump = true;
		} else {
			expected_path = argv[i];
		}
	}

	if (dump) {
		for (size_t i = 0; i < entry_count; i++) {
			printf("%s %zu\n", entries[i].name, entries[i].offset);
		}
		return 0;
	}

	if (expected_path == NULL) {
		fprintf(stderr, "usage: %s [--dump] <expected-offsets>\n", argv[0]);
		return 2;
	}

	FILE *f = fopen(expected_path, "r");
	if (f == NULL) {
		perror(expected_path);
		return 2;
	}

	size_t index = 0;
	int failures = 0;
	char line[256];
	while (fgets(line, sizeof(line), f) != NULL) {
		char name[192];
		size_t offset;
		if (sscanf(line, "%191s %zu", name, &offset) != 2) {
			continue; // blank line or comment
		}
		if (index >= entry_count) {
			fprintf(stderr, "abi: %s is missing from this tree\n", name);
			failures++;
			break;
		}
		if (strcmp(entries[index].name, name) != 0) {
			fprintf(stderr, "abi: expected %s at position %zu, found %s: a field "
				"was inserted before it\n", name, index, entries[index].name);
			failures++;
			break;
		}
		if (entries[index].offset != offset) {
			fprintf(stderr, "abi: %s is at %zu, upstream has it at %zu: a field "
				"was inserted before it\n", name, entries[index].offset, offset);
			failures++;
		}
		index++;
	}
	fclose(f);

	if (failures == 0) {
		printf("abi: %zu upstream fields keep their offsets\n", index);
		return 0;
	}
	return 1;
}
