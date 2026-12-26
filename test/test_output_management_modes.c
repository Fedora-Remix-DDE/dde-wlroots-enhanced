// Checks what a wlr-output-management client sees when the mode list of an
// output changes while the output exists.
//
// Needs the static library and client bindings of the protocol, see the
// comment in test/run-mode-tests.sh.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_management_v1.h>
#include "wlr-output-management-unstable-v1-client-protocol.h"

struct client_mode {
	struct zwlr_output_mode_v1 *proxy;
	int width, height;
	bool preferred, finished;
};

struct client {
	struct wl_display *display;
	struct zwlr_output_manager_v1 *manager;
	struct zwlr_output_head_v1 *head;
	struct client_mode modes[16];
	size_t modes_len;
	struct zwlr_output_mode_v1 *current;
	uint32_t serial;
	int done;
};

static struct wl_display *server;
static struct wl_event_loop *loop;
static struct wlr_output *output;
static struct wlr_output_manager_v1 *manager;
static struct wlr_output_mode *applied_mode;
static int applied;

static void mode_size(void *data, struct zwlr_output_mode_v1 *proxy,
		int32_t width, int32_t height) {
	struct client_mode *mode = data;
	mode->width = width;
	mode->height = height;
}
static void mode_refresh(void *data, struct zwlr_output_mode_v1 *proxy,
		int32_t refresh) {}
static void mode_preferred(void *data, struct zwlr_output_mode_v1 *proxy) {
	((struct client_mode *)data)->preferred = true;
}
static void mode_finished(void *data, struct zwlr_output_mode_v1 *proxy) {
	((struct client_mode *)data)->finished = true;
}
static const struct zwlr_output_mode_v1_listener mode_listener = {
	.size = mode_size,
	.refresh = mode_refresh,
	.preferred = mode_preferred,
	.finished = mode_finished,
};

static void noop() {}
static void head_mode(void *data, struct zwlr_output_head_v1 *head,
		struct zwlr_output_mode_v1 *proxy) {
	struct client *client = data;
	assert(client->modes_len < 16);
	struct client_mode *mode = &client->modes[client->modes_len++];
	mode->proxy = proxy;
	zwlr_output_mode_v1_add_listener(proxy, &mode_listener, mode);
}
static void head_current_mode(void *data, struct zwlr_output_head_v1 *head,
		struct zwlr_output_mode_v1 *proxy) {
	((struct client *)data)->current = proxy;
}
static const struct zwlr_output_head_v1_listener head_listener = {
	.name = noop, .description = noop, .physical_size = noop,
	.mode = head_mode, .enabled = noop, .current_mode = head_current_mode,
	.position = noop, .transform = noop, .scale = noop, .finished = noop,
	.make = noop, .model = noop, .serial_number = noop, .adaptive_sync = noop,
};

static void manager_head(void *data, struct zwlr_output_manager_v1 *proxy,
		struct zwlr_output_head_v1 *head) {
	struct client *client = data;
	client->head = head;
	zwlr_output_head_v1_add_listener(head, &head_listener, client);
}
static void manager_done(void *data, struct zwlr_output_manager_v1 *proxy,
		uint32_t serial) {
	struct client *client = data;
	client->serial = serial;
	client->done++;
}
static const struct zwlr_output_manager_v1_listener manager_listener = {
	.head = manager_head, .done = manager_done, .finished = noop,
};

static void registry_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct client *client = data;
	if (strcmp(interface, zwlr_output_manager_v1_interface.name) == 0) {
		client->manager = wl_registry_bind(registry, name,
			&zwlr_output_manager_v1_interface, 4);
		zwlr_output_manager_v1_add_listener(client->manager,
			&manager_listener, client);
	}
}
static const struct wl_registry_listener registry_listener = {
	.global = registry_global, .global_remove = noop,
};

// Both ends live in this thread: move messages until neither has any left
static void settle(struct client *client) {
	for (int i = 0; i < 8; i++) {
		wl_display_flush(client->display);
		wl_event_loop_dispatch(loop, 0);
		wl_display_flush_clients(server);
		while (wl_display_prepare_read(client->display) != 0) {
			wl_display_dispatch_pending(client->display);
		}
		wl_display_read_events(client->display);
		wl_display_dispatch_pending(client->display);
	}
	assert(wl_display_get_error(client->display) == 0);
}

static void client_connect(struct client *client) {
	int fds[2];
	assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, fds) == 0);
	assert(wl_client_create(server, fds[0]) != NULL);
	client->display = wl_display_connect_to_fd(fds[1]);
	assert(client->display != NULL);
	struct wl_registry *registry = wl_display_get_registry(client->display);
	wl_registry_add_listener(registry, &registry_listener, client);
	settle(client);
	assert(client->head != NULL && client->done == 1);
}

static struct client_mode *find(struct client *client, int width, int height) {
	struct client_mode *found = NULL;
	for (size_t i = 0; i < client->modes_len; i++) {
		struct client_mode *mode = &client->modes[i];
		if (mode->width == width && mode->height == height && !mode->finished) {
			assert(found == NULL);
			found = mode;
		}
	}
	return found;
}

static void publish(void) {
	struct wlr_output_configuration_v1 *config = wlr_output_configuration_v1_create();
	struct wlr_output_configuration_head_v1 *head =
		wlr_output_configuration_head_v1_create(config, output);
	head->state.enabled = true;
	wlr_output_manager_v1_set_configuration(manager, config);
}

static void handle_apply(struct wl_listener *listener, void *data) {
	struct wlr_output_configuration_v1 *config = data;
	struct wlr_output_configuration_head_v1 *head =
		wl_container_of(config->heads.next, head, link);
	applied_mode = head->state.mode;
	applied++;
	wlr_output_configuration_v1_send_failed(config);
	wlr_output_configuration_v1_destroy(config);
}

static void client_apply(struct client *client, struct client_mode *mode) {
	struct zwlr_output_configuration_v1 *config =
		zwlr_output_manager_v1_create_configuration(client->manager, client->serial);
	struct zwlr_output_configuration_head_v1 *head =
		zwlr_output_configuration_v1_enable_head(config, client->head);
	zwlr_output_configuration_head_v1_set_mode(head, mode->proxy);
	zwlr_output_configuration_v1_apply(config);
	settle(client);
}

int main(void) {
	server = wl_display_create();
	loop = wl_display_get_event_loop(server);
	struct wlr_backend *backend = wlr_headless_backend_create(loop);
	assert(wlr_backend_start(backend));
	output = wlr_headless_add_output(backend, 3456, 2160);
	manager = wlr_output_manager_v1_create(server);
	struct wl_listener apply = { .notify = handle_apply };
	wl_signal_add(&manager->events.apply, &apply);

	struct wlr_output_mode hidden = {
		.width = 3456, .height = 2160, .refresh = 120000, .preferred = true };
	struct wlr_output_mode shown = {
		.width = 3456, .height = 2234, .refresh = 120000, .preferred = true };
	struct wlr_output_mode shared = {
		.width = 1920, .height = 1080, .refresh = 60000 };

	wl_list_insert(output->modes.prev, &hidden.link);
	wl_list_insert(output->modes.prev, &shared.link);
	output->current_mode = &hidden;
	publish();

	struct client a = {0};
	client_connect(&a);
	assert(a.modes_len == 2);
	struct client_mode *a_hidden = find(&a, 3456, 2160);
	assert(a_hidden != NULL && a.current == a_hidden->proxy);

	// Publishing the same thing again is not a change
	publish();
	settle(&a);
	assert(a.done == 1 && a.modes_len == 2);

	// The mode in use is replaced on the list by another one
	wl_list_remove(&hidden.link);
	wl_list_insert(&output->modes, &shown.link);

	// A client which doesn't know yet can still ask for the old mode
	client_apply(&a, a_hidden);
	assert(applied == 1 && applied_mode == &hidden);

	publish();
	settle(&a);
	assert(a.done == 2);
	struct client_mode *a_shown = find(&a, 3456, 2234);
	assert(a_shown != NULL && a_shown->preferred);
	assert(!a_hidden->finished && a.current == a_hidden->proxy);

	// A client binding now is told about the mode in use, too
	struct client b = {0};
	client_connect(&b);
	assert(b.modes_len == 3);
	assert(b.current == find(&b, 3456, 2160)->proxy);

	// Once the output uses the new mode the old one is retired
	output->current_mode = &shown;
	publish();
	settle(&a);
	settle(&b);
	assert(a.done == 3 && a.current == a_shown->proxy);
	assert(a_hidden->finished && find(&a, 1920, 1080) != NULL);
	assert(find(&b, 3456, 2160) == NULL);

	// A retired mode object is inert. Using it is not a protocol error, and
	// not a request for a custom mode either.
	client_apply(&a, a_hidden);
	assert(applied == 2 && applied_mode == &shown);

	// The mode comes back as a new object
	wl_list_remove(&shown.link);
	wl_list_insert(&output->modes, &hidden.link);
	output->current_mode = &hidden;
	publish();
	settle(&a);
	assert(a_shown->finished);
	assert(find(&a, 3456, 2160) != NULL && find(&a, 3456, 2160) != a_hidden);
	assert(a.current == find(&a, 3456, 2160)->proxy);

	printf("output management modes: OK\n");
	fflush(stdout);
	_exit(0);
}
