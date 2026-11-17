/*
 * ext-background-effect-v1 as a wire protocol, not as a set of handlers: a real
 * client on one end of a socketpair and the compositor on the other, in one
 * process, so the test sees exactly what a client sees. Calling the handlers
 * with hand-made resources would test the handlers and would miss the things
 * this file is about — copy semantics, double buffering, an error posted on a
 * destroyed surface.
 *
 * What is checked (docs/plan-umbrella.md F2b):
 *
 * 1. the capabilities the compositor advertises at bind — the value, not "an
 *    event arrived", and twice, so a hardcoded 1 cannot pass both;
 * 2. a second object on the same surface is the background_effect_exists error;
 * 3. set_blur_region has copy semantics: the region is destroyed before the
 *    commit and the server still has it;
 * 4. a NULL region removes the effect at the commit;
 * 5. the compositor clips the region to the surface size, as the protocol says
 *    it must;
 * 6. destroying the object removes the region, and the surface outlives it;
 * 7. a destroyed surface leaves the object inert and set_blur_region answers
 *    with surface_destroyed;
 * 8. the scene wires the effect itself (F3): a surface in a scene gets a blur
 *    node of the region's size and place, below its own content, and the node
 *    goes away with the region, the object and the surface.
 *
 * The case in the plan that is *not* here — a capability that goes away at
 * runtime — needs an API to change a manager's capabilities after creation, and
 * no compositor in this project has a use for it: a manager is created with the
 * capabilities its compositor has, and turning blur off means not creating it
 * (dwl) or turning the pass off. It is dropped rather than half-tested
 * (docs/changelog/effects.md).
 */
#include <assert.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <wayland-client-core.h>
#include <wayland-client-protocol.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_ext_background_effect_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_shm.h>

#include "ext-background-effect-v1-client-protocol.h"

#define BLUR EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR

struct test {
	struct wl_display *display;
	struct wl_event_loop *loop;
	struct wl_client *client;
	struct wlr_compositor *compositor;
	struct wlr_surface *surface;

	struct wl_listener new_surface;
	struct wl_listener surface_destroy;

	// The client end
	struct wl_display *client_display;
	struct wl_registry *registry;
	struct wl_compositor *client_compositor;
	struct wl_shm *shm;
	struct ext_background_effect_manager_v1 *manager;
	uint32_t capabilities;
	bool got_capabilities;
	struct wl_surface *client_surface;
};

static bool attach_buffer(struct test *t, int width, int height);

static void handle_new_surface(struct wl_listener *listener, void *data) {
	struct test *t = wl_container_of(listener, t, new_surface);
	t->surface = data;
}

static void handle_surface_destroy(struct wl_listener *listener, void *data) {
	struct test *t = wl_container_of(listener, t, surface_destroy);
	wl_list_remove(&t->surface_destroy.link);
	t->surface = NULL;
}

static void handle_capabilities(void *data,
		struct ext_background_effect_manager_v1 *manager, uint32_t capabilities) {
	struct test *t = data;
	t->capabilities = capabilities;
	t->got_capabilities = true;
}

static const struct ext_background_effect_manager_v1_listener manager_listener = {
	.capabilities = handle_capabilities,
};

static void handle_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	struct test *t = data;
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		t->client_compositor = wl_registry_bind(registry, name,
			&wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		t->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, ext_background_effect_manager_v1_interface.name) == 0) {
		t->manager = wl_registry_bind(registry, name,
			&ext_background_effect_manager_v1_interface, 1);
		ext_background_effect_manager_v1_add_listener(t->manager,
			&manager_listener, t);
	}
}

static void handle_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = handle_global,
	.global_remove = handle_global_remove,
};

/*
 * Both ends are this process, so there is nothing to wait for: the client's
 * requests are already in the socket when the server's loop runs, and the
 * server's events are already in the other socket when the client reads. No
 * sleeps and no blocking poll — a protocol that stops answering has to fail the
 * test, not hang the suite.
 */
static void client_read(struct test *t) {
	struct pollfd pfd = {
		.fd = wl_display_get_fd(t->client_display),
		.events = POLLIN,
	};

	while (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR))) {
		if (wl_display_prepare_read(t->client_display) != 0) {
			wl_display_dispatch_pending(t->client_display);
			wl_display_flush(t->client_display);
			continue;
		}
		if (wl_display_read_events(t->client_display) != 0) {
			break;
		}
		wl_display_dispatch_pending(t->client_display);
		wl_display_flush(t->client_display);
	}
}

static void pump(struct test *t) {
	wl_display_flush(t->client_display);

	while (wl_event_loop_dispatch(t->loop, 0) > 0) {
		wl_display_flush_clients(t->display);
	}
	wl_display_flush_clients(t->display);

	client_read(t);
}

/* A compositor, the manager, and a client that has bound everything it needs. */
static bool test_init(struct test *t, uint32_t capabilities) {
	int sockets[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) {
		perror("socketpair");
		return false;
	}

	t->display = wl_display_create();
	assert(t->display != NULL);
	t->loop = wl_display_get_event_loop(t->display);

	t->client = wl_client_create(t->display, sockets[0]);
	assert(t->client != NULL);

	t->compositor = wlr_compositor_create(t->display, 5, NULL);
	assert(t->compositor != NULL);

	t->new_surface.notify = handle_new_surface;
	wl_signal_add(&t->compositor->events.new_surface, &t->new_surface);

	// wl_shm, so the client can give its surface a size that is not 0. It has to
	// be wlroots' global: it is what teaches the surface how to read a wl_buffer
	// (wl_display_init_shm() would leave the commit with "Unknown buffer type").
	// DRM formats, not wl_shm ones: wlr_shm_create() takes fourcc
	const uint32_t formats[] = {
		DRM_FORMAT_ARGB8888,
		DRM_FORMAT_XRGB8888,
	};
	assert(wlr_shm_create(t->display, 1, formats, 2) != NULL);

	struct wlr_ext_background_effect_manager_v1 *manager =
		wlr_ext_background_effect_manager_v1_create(t->display, 1, capabilities);
	assert(manager != NULL);

	t->client_display = wl_display_connect_to_fd(sockets[1]);
	assert(t->client_display != NULL);

	t->registry = wl_display_get_registry(t->client_display);
	assert(t->registry != NULL);
	wl_registry_add_listener(t->registry, &registry_listener, t);

	pump(t);
	if (t->client_compositor == NULL || t->manager == NULL) {
		fprintf(stderr, "protocol: the client did not bind its globals\n");
		return false;
	}

	t->client_surface = wl_compositor_create_surface(t->client_compositor);
	assert(t->client_surface != NULL);

	struct wl_callback *done = wl_display_sync(t->client_display);
	assert(done != NULL);
	(void)done;

	// The compositor creates the wlr_surface from the first commit
	wl_surface_commit(t->client_surface);
	pump(t);

	if (t->surface == NULL) {
		fprintf(stderr, "protocol: the compositor did not see the surface\n");
		return false;
	}

	t->surface_destroy.notify = handle_surface_destroy;
	wl_signal_add(&t->surface->events.destroy, &t->surface_destroy);

	// Every case works on a surface that has a size, because the clip in case 5
	// is against it and a real client always commits a buffer
	if (!attach_buffer(t, 64, 48)) {
		return false;
	}
	wl_surface_commit(t->client_surface);
	pump(t);
	if (t->surface->current.width != 64 || t->surface->current.height != 48) {
		fprintf(stderr, "protocol: the surface is %dx%d, not 64x48\n",
			t->surface->current.width, t->surface->current.height);
		return false;
	}
	return true;
}

static void test_fini(struct test *t) {
	// wlroots asserts that nothing is left listening when an object is freed. A
	// listener that was never added has a NULL link, because the context is
	// zeroed.
	if (t->new_surface.link.prev != NULL) {
		wl_list_remove(&t->new_surface.link);
	}
	if (t->surface_destroy.link.prev != NULL) {
		wl_list_remove(&t->surface_destroy.link);
	}
	t->surface = NULL;
	if (t->client_surface != NULL) {
		wl_surface_destroy(t->client_surface);
	}
	wl_display_disconnect(t->client_display);
	wl_display_destroy_clients(t->display);
	wl_display_destroy(t->display);
	memset(t, 0, sizeof(*t));
}

static struct ext_background_effect_surface_v1 *get_effect(struct test *t) {
	struct ext_background_effect_surface_v1 *effect =
		ext_background_effect_manager_v1_get_background_effect(t->manager,
			t->client_surface);
	assert(effect != NULL);
	return effect;
}

static bool region_is(const pixman_region32_t *region, int x, int y,
		int width, int height) {
	pixman_region32_t want;
	pixman_region32_init_rect(&want, x, y, width, height);
	bool same = pixman_region32_equal(region, &want);
	pixman_region32_fini(&want);
	return same;
}

static void region_print(const char *name, const pixman_region32_t *region) {
	pixman_box32_t box = *pixman_region32_extents((pixman_region32_t *)region);
	fprintf(stderr, "protocol: %s: region is %dx%d+%d+%d\n", name,
		box.x2 - box.x1, box.y2 - box.y1, box.x1, box.y1);
}

/* Gives the surface a size from a real buffer, because the clip in case 5 is
 * against it and a surface with no buffer has no size to clip to. */
static bool attach_buffer(struct test *t, int width, int height) {
	const int stride = width * 4;
	const int size = stride * height;

	char path[] = "/tmp/wlr-ext-background-effect-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) {
		perror("mkstemp");
		return false;
	}
	unlink(path);
	if (ftruncate(fd, size) != 0) {
		perror("ftruncate");
		close(fd);
		return false;
	}
	void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED) {
		perror("mmap");
		close(fd);
		return false;
	}
	memset(data, 0xff, size);

	struct wl_shm_pool *pool = wl_shm_create_pool(t->shm, fd, size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height,
		stride, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);

	wl_surface_attach(t->client_surface, buffer, 0, 0);
	// The buffer and the mapping stay alive for the rest of the test: the
	// server may read it at any commit, and destroying it here would be a race
	// the test does not need to have.
	return true;
}

/* 1. The capabilities of the compositor, at bind. */
static bool test_capabilities(void) {
	bool ok = true;

	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}
	pump(&t);
	if (!t.got_capabilities) {
		fprintf(stderr, "capabilities: the manager sent no capabilities\n");
		ok = false;
	} else if (t.capabilities != BLUR) {
		fprintf(stderr, "capabilities: advertised %#x, expected %#x\n",
			t.capabilities, BLUR);
		ok = false;
	}
	test_fini(&t);

	// And a compositor without the effect, because a manager that always sends
	// 1 would pass the first half
	memset(&t, 0, sizeof(t));
	if (!test_init(&t, 0)) {
		test_fini(&t);
		return false;
	}
	pump(&t);
	if (!t.got_capabilities || t.capabilities != 0) {
		fprintf(stderr, "capabilities: a compositor without the effect "
			"advertised %#x\n", t.capabilities);
		ok = false;
	}
	test_fini(&t);

	return ok;
}

/* 2. A second object on the same surface. */
static bool test_second_object(void) {
	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}

	struct ext_background_effect_surface_v1 *first = get_effect(&t);
	pump(&t);

	// The first one is fine; the second is the error
	struct ext_background_effect_surface_v1 *second = get_effect(&t);
	pump(&t);

	bool ok = true;
	const struct wl_interface *iface = NULL;
	uint32_t id = 0;
	uint32_t code = wl_display_get_protocol_error(t.client_display, &iface, &id);
	if (wl_display_get_error(t.client_display) == 0) {
		fprintf(stderr, "second_object: the compositor accepted a second "
			"object on the same surface\n");
		ok = false;
	} else if (iface != &ext_background_effect_manager_v1_interface) {
		fprintf(stderr, "second_object: the error came from another "
			"interface\n");
		ok = false;
	} else if (code != EXT_BACKGROUND_EFFECT_MANAGER_V1_ERROR_BACKGROUND_EFFECT_EXISTS) {
		fprintf(stderr, "second_object: error %u, expected %u\n", code,
			EXT_BACKGROUND_EFFECT_MANAGER_V1_ERROR_BACKGROUND_EFFECT_EXISTS);
		ok = false;
	}

	(void)first;
	(void)second;
	test_fini(&t);
	return ok;
}

/* 3. set_blur_region has copy semantics. */
static bool test_region_copy(void) {
	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}

	struct wl_region *region = wl_compositor_create_region(t.client_compositor);
	wl_region_add(region, 0, 0, 10, 10);

	struct ext_background_effect_surface_v1 *effect = get_effect(&t);
	ext_background_effect_surface_v1_set_blur_region(effect, region);
	// Destroyed before the commit: the server must have copied it
	wl_region_destroy(region);

	wl_surface_commit(t.client_surface);
	pump(&t);

	bool ok = true;
	const struct wlr_ext_background_effect_surface_v1_state *state =
		wlr_ext_background_effect_v1_get_surface_state(t.surface);
	if (state == NULL) {
		fprintf(stderr, "region_copy: the surface has no effect state\n");
		ok = false;
	} else if (!region_is(&state->blur_region, 0, 0, 10, 10)) {
		region_print("region_copy", &state->blur_region);
		ok = false;
	}

	test_fini(&t);
	return ok;
}

/* 4. A NULL region removes the effect at the commit. */
static bool test_null_region(void) {
	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}

	struct wl_region *region = wl_compositor_create_region(t.client_compositor);
	wl_region_add(region, 0, 0, 10, 10);

	struct ext_background_effect_surface_v1 *effect = get_effect(&t);
	ext_background_effect_surface_v1_set_blur_region(effect, region);
	wl_region_destroy(region);
	wl_surface_commit(t.client_surface);
	pump(&t);

	bool ok = true;
	const struct wlr_ext_background_effect_surface_v1_state *state =
		wlr_ext_background_effect_v1_get_surface_state(t.surface);
	if (state == NULL || pixman_region32_empty(&state->blur_region)) {
		fprintf(stderr, "null_region: the region never arrived\n");
		ok = false;
	}

	ext_background_effect_surface_v1_set_blur_region(effect, NULL);
	wl_surface_commit(t.client_surface);
	pump(&t);

	state = wlr_ext_background_effect_v1_get_surface_state(t.surface);
	if (state == NULL) {
		fprintf(stderr, "null_region: the effect object is gone\n");
		ok = false;
	} else if (!pixman_region32_empty(&state->blur_region)) {
		region_print("null_region: the region survived a NULL set",
			&state->blur_region);
		ok = false;
	}

	test_fini(&t);
	return ok;
}

/* 5. The region is clipped by the compositor to the surface size. */
static bool test_region_clipped(void) {
	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}

	bool ok = true;

	struct wl_region *region = wl_compositor_create_region(t.client_compositor);
	wl_region_add(region, 0, 0, 100, 100);

	struct ext_background_effect_surface_v1 *effect = get_effect(&t);
	ext_background_effect_surface_v1_set_blur_region(effect, region);
	wl_region_destroy(region);
	wl_surface_commit(t.client_surface);
	pump(&t);

	const struct wlr_ext_background_effect_surface_v1_state *state =
		wlr_ext_background_effect_v1_get_surface_state(t.surface);
	if (state == NULL) {
		fprintf(stderr, "region_clipped: the surface has no effect state\n");
		ok = false;
	} else if (!region_is(&state->blur_region, 0, 0, 64, 48)) {
		fprintf(stderr, "region_clipped: the region is not clipped to the "
			"surface size\n");
		region_print("region_clipped", &state->blur_region);
		ok = false;
	}

	test_fini(&t);
	return ok;
}

/* 6. destroy removes the regions, and the surface keeps working. */
static bool test_object_destroy(void) {
	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}

	struct wl_region *region = wl_compositor_create_region(t.client_compositor);
	wl_region_add(region, 0, 0, 10, 10);

	struct ext_background_effect_surface_v1 *effect = get_effect(&t);
	ext_background_effect_surface_v1_set_blur_region(effect, region);
	wl_region_destroy(region);
	wl_surface_commit(t.client_surface);
	pump(&t);

	bool ok = true;
	const struct wlr_ext_background_effect_surface_v1_state *state =
		wlr_ext_background_effect_v1_get_surface_state(t.surface);
	if (state == NULL || pixman_region32_empty(&state->blur_region)) {
		fprintf(stderr, "object_destroy: the region never arrived\n");
		ok = false;
	}

	ext_background_effect_surface_v1_destroy(effect);
	wl_surface_commit(t.client_surface);
	pump(&t);

	if (wlr_ext_background_effect_v1_get_surface_state(t.surface) != NULL) {
		fprintf(stderr, "object_destroy: the region outlived the object\n");
		ok = false;
	}
	if (t.surface == NULL) {
		fprintf(stderr, "object_destroy: the surface went with the object\n");
		ok = false;
	}

	test_fini(&t);
	return ok;
}

/* 7. A destroyed surface leaves the object inert. */
static bool test_surface_destroyed(void) {
	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}

	struct ext_background_effect_surface_v1 *effect = get_effect(&t);
	pump(&t);

	wl_surface_destroy(t.client_surface);
	t.client_surface = NULL;
	pump(&t);

	bool ok = true;
	if (t.surface != NULL) {
		fprintf(stderr, "surface_destroyed: the surface outlived its "
			"destroy request\n");
		ok = false;
	}

	// Inert is not "unusable by the client": the request is answered with the
	// error the protocol defines, and the object is not a use-after-free
	ext_background_effect_surface_v1_set_blur_region(effect, NULL);
	pump(&t);

	const struct wl_interface *iface = NULL;
	uint32_t id = 0;
	uint32_t code = wl_display_get_protocol_error(t.client_display, &iface, &id);
	if (wl_display_get_error(t.client_display) == 0) {
		fprintf(stderr, "surface_destroyed: set_blur_region on a destroyed "
			"surface was accepted\n");
		ok = false;
	} else if (iface != &ext_background_effect_surface_v1_interface) {
		fprintf(stderr, "surface_destroyed: the error came from another "
			"interface\n");
		ok = false;
	} else if (code != EXT_BACKGROUND_EFFECT_SURFACE_V1_ERROR_SURFACE_DESTROYED) {
		fprintf(stderr, "surface_destroyed: error %u, expected %u\n", code,
			EXT_BACKGROUND_EFFECT_SURFACE_V1_ERROR_SURFACE_DESTROYED);
		ok = false;
	}

	test_fini(&t);
	return ok;
}

/* How many blur nodes a tree holds, and the first of them. The scene builds the
 * one the protocol asks for (F3), so a scene is the only way to see it: nothing
 * in the protocol object says what was created. */
static int count_blur_nodes(struct wlr_scene_tree *tree) {
	int count = 0;
	struct wlr_scene_node *node;
	wl_list_for_each(node, &tree->children, link) {
		if (node->type == WLR_SCENE_NODE_BLUR) {
			count++;
		}
		if (node->type == WLR_SCENE_NODE_TREE) {
			count += count_blur_nodes(wlr_scene_tree_from_node(node));
		}
	}
	return count;
}

static struct wlr_scene_blur *first_blur_node(struct wlr_scene_tree *tree) {
	struct wlr_scene_node *node;
	wl_list_for_each(node, &tree->children, link) {
		if (node->type == WLR_SCENE_NODE_BLUR) {
			return wlr_scene_blur_from_node(node);
		}
	}
	return NULL;
}

/* Where a node sits among its siblings: the blur has to be drawn before the
 * surface's own content, so its index is lower. */
static int sibling_index(struct wlr_scene_tree *tree,
		struct wlr_scene_node *want) {
	int index = 0;
	struct wlr_scene_node *node;
	wl_list_for_each(node, &tree->children, link) {
		if (node == want) {
			return index;
		}
		index++;
	}
	return -1;
}

static void set_region(struct test *t, struct ext_background_effect_surface_v1 *effect,
		int x, int y, int width, int height) {
	if (width <= 0 || height <= 0) {
		ext_background_effect_surface_v1_set_blur_region(effect, NULL);
	} else {
		struct wl_region *region = wl_compositor_create_region(t->client_compositor);
		wl_region_add(region, x, y, width, height);
		ext_background_effect_surface_v1_set_blur_region(effect, region);
		// Destroyed right after the request: the protocol says the server copies
		wl_region_destroy(region);
	}
	wl_surface_commit(t->client_surface);
	pump(t);
}

/* 8. The scene owns the node (F3). */
static bool test_scene_wiring(void) {
	struct test t = {0};
	if (!test_init(&t, BLUR)) {
		test_fini(&t);
		return false;
	}

	bool ok = true;

	// A scene with the surface in it, which is all a compositor has to do
	struct wlr_scene *scene = wlr_scene_create();
	assert(scene != NULL);
	struct wlr_scene_surface *scene_surface =
		wlr_scene_surface_create(&scene->tree, t.surface);
	assert(scene_surface != NULL);
	struct wlr_scene_tree *tree = scene_surface->buffer->node.parent;

	if (count_blur_nodes(tree) != 0) {
		fprintf(stderr, "scene_wiring: a surface with no region got a blur "
			"node\n");
		ok = false;
	}

	struct ext_background_effect_surface_v1 *effect = get_effect(&t);
	set_region(&t, effect, 10, 10, 20, 15);

	struct wlr_scene_blur *blur = first_blur_node(tree);
	if (blur == NULL || count_blur_nodes(tree) != 1) {
		fprintf(stderr, "scene_wiring: the scene did not create a blur node\n");
		ok = false;
	} else if (blur->width != 20 || blur->height != 15 ||
			blur->node.x != 10 || blur->node.y != 10) {
		fprintf(stderr, "scene_wiring: the node is %dx%d at %d,%d, expected "
			"20x15 at 10,10\n", blur->width, blur->height, blur->node.x,
			blur->node.y);
		ok = false;
	} else if (sibling_index(tree, &blur->node) >
			sibling_index(tree, &scene_surface->buffer->node)) {
		fprintf(stderr, "scene_wiring: the blur node is above the surface's "
			"content\n");
		ok = false;
	}

	// A new region moves and resizes the same node
	set_region(&t, effect, 0, 0, 64, 48);
	blur = first_blur_node(tree);
	if (blur == NULL || blur->width != 64 || blur->height != 48 ||
			blur->node.x != 0 || blur->node.y != 0) {
		fprintf(stderr, "scene_wiring: a new region did not reach the node\n");
		ok = false;
	}

	// An empty region is "no effect": the node is the effect
	set_region(&t, effect, 0, 0, 0, 0);
	if (count_blur_nodes(tree) != 0) {
		fprintf(stderr, "scene_wiring: the node outlived an empty region\n");
		ok = false;
	}

	// ...and so is destroying the object, with the surface staying in the scene
	set_region(&t, effect, 4, 4, 8, 8);
	ext_background_effect_surface_v1_destroy(effect);
	wl_surface_commit(t.client_surface);
	pump(&t);
	if (count_blur_nodes(tree) != 0) {
		fprintf(stderr, "scene_wiring: the node outlived the effect object\n");
		ok = false;
	}

	// The surface dying takes it too, and no tree teardown order frees it
	// twice: the node is a sibling of the buffer node, not a child of it
	effect = get_effect(&t);
	set_region(&t, effect, 2, 2, 30, 20);
	if (count_blur_nodes(tree) != 1) {
		fprintf(stderr, "scene_wiring: the scene did not wire the object "
			"again\n");
		ok = false;
	}
	wlr_scene_node_destroy(&scene->tree.node);
	if (count_blur_nodes(tree) != 0) {
		fprintf(stderr, "scene_wiring: the node outlived the scene\n");
		ok = false;
	}

	test_fini(&t);
	return ok;
}

struct check {
	const char *name;
	bool (*run)(void);
};

int main(void) {
	const struct check checks[] = {
		{"capabilities", test_capabilities},
		{"second_object", test_second_object},
		{"region_copy", test_region_copy},
		{"null_region", test_null_region},
		{"region_clipped", test_region_clipped},
		{"object_destroy", test_object_destroy},
		{"surface_destroyed", test_surface_destroyed},
		{"scene_wiring", test_scene_wiring},
	};

	bool ok = true;
	for (size_t i = 0; i < sizeof(checks) / sizeof(checks[0]); i++) {
		bool pass = checks[i].run();
		fprintf(stderr, "protocol: %s: %s\n", checks[i].name,
			pass ? "ok" : "FAILED");
		ok = pass && ok;
	}

	if (!ok) {
		fprintf(stderr, "protocol: FAILED\n");
		return 1;
	}

	printf("protocol: ext-background-effect-v1 answers as a client expects\n");
	return 0;
}
