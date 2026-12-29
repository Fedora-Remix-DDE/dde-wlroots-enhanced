// Runs scan_drm_connectors() against a fake KMS device whose connectors change
// their mode lists while they stay connected.
//
// The drmMode*() calls the scan makes are defined here and take the place of
// the ones in libdrm. See test/run-mode-tests.sh for how to build it.
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wlr/backend/drm.h>
#include <wlr/backend/interface.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>
#include "backend/drm/drm.h"

#define PREFERRED (DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED)

enum { PANEL, MONITOR, CONNECTORS };

struct fake_connector {
	drmModeModeInfo modes[8];
	int modes_len;
	int mm_height;
	drmModeConnection connection;
};

static struct fake_connector fake[CONNECTORS];

drmModeResPtr drmModeGetResources(int fd) {
	drmModeRes *res = calloc(1, sizeof(*res));
	res->count_connectors = CONNECTORS;
	res->connectors = calloc(CONNECTORS, sizeof(uint32_t));
	for (int i = 0; i < CONNECTORS; i++) {
		res->connectors[i] = i + 1;
	}
	return res;
}
void drmModeFreeResources(drmModeResPtr res) {
	free(res->connectors);
	free(res);
}
drmModeConnectorPtr drmModeGetConnector(int fd, uint32_t id) {
	struct fake_connector *from = &fake[id - 1];
	drmModeConnector *conn = calloc(1, sizeof(*conn));
	conn->connector_id = id;
	conn->connector_type = id - 1 == PANEL ?
		DRM_MODE_CONNECTOR_eDP : DRM_MODE_CONNECTOR_DisplayPort;
	conn->connector_type_id = 1;
	conn->connection = from->connection;
	conn->mmWidth = 346;
	conn->mmHeight = from->mm_height;
	conn->count_modes = from->modes_len;
	conn->modes = calloc(from->modes_len + 1, sizeof(conn->modes[0]));
	memcpy(conn->modes, from->modes, from->modes_len * sizeof(conn->modes[0]));
	return conn;
}
void drmModeFreeConnector(drmModeConnectorPtr conn) {
	free(conn->modes);
	free(conn);
}
uint32_t drmModeConnectorGetPossibleCrtcs(int fd, const drmModeConnector *conn) {
	return 1;
}
drmModeObjectPropertiesPtr drmModeObjectGetProperties(int fd, uint32_t id,
		uint32_t type) {
	return calloc(1, sizeof(drmModeObjectProperties));
}
void drmModeFreeObjectProperties(drmModeObjectPropertiesPtr props) {
	free(props);
}

static drmModeModeInfo make_mode(int width, int height, int hz, uint32_t type) {
	drmModeModeInfo mode = {
		.clock = (uint32_t)((int64_t)(width + 100) * (height + 50) * hz / 1000),
		.hdisplay = width, .hsync_start = width + 10,
		.hsync_end = width + 20, .htotal = width + 100,
		.vdisplay = height, .vsync_start = height + 10,
		.vsync_end = height + 20, .vtotal = height + 50,
		.vrefresh = hz, .type = type,
	};
	snprintf(mode.name, sizeof(mode.name), "%dx%d", width, height);
	return mode;
}

struct watch {
	struct wl_listener request, destroy;
	int requests, destroyed, custom_width;
	struct wlr_output_mode *requested;
};

static struct wlr_drm_backend drm;
static struct wlr_output *outputs[CONNECTORS];
static struct watch watches[CONNECTORS];
static int new_outputs;

static void handle_request(struct wl_listener *listener, void *data) {
	struct watch *watch = wl_container_of(listener, watch, request);
	struct wlr_output_event_request_state *event = data;
	assert(event->state->committed == WLR_OUTPUT_STATE_MODE);
	bool fixed = event->state->mode_type == WLR_OUTPUT_STATE_MODE_FIXED;
	watch->requested = fixed ? event->state->mode : NULL;
	watch->custom_width = fixed ? 0 : event->state->custom_mode.width;
	watch->requests++;
}
static void handle_destroy(struct wl_listener *listener, void *data) {
	struct watch *watch = wl_container_of(listener, watch, destroy);
	wl_list_remove(&watch->request.link);
	wl_list_remove(&watch->destroy.link);
	watch->destroyed++;
}
static void handle_new_output(struct wl_listener *listener, void *data) {
	struct wlr_output *output = data;
	int i = strcmp(output->name, "eDP-1") == 0 ? PANEL : MONITOR;
	outputs[i] = output;
	watches[i].request.notify = handle_request;
	wl_signal_add(&output->events.request_state, &watches[i].request);
	watches[i].destroy.notify = handle_destroy;
	wl_signal_add(&output->events.destroy, &watches[i].destroy);
	new_outputs++;
}

static struct wlr_output_mode *find(struct wlr_output *output, int width, int height) {
	struct wlr_output_mode *mode;
	wl_list_for_each(mode, &output->modes, link) {
		if (mode->width == width && mode->height == height) {
			return mode;
		}
	}
	return NULL;
}

static void panel_hidden(void) {
	fake[PANEL].modes[0] = make_mode(3456, 2160, 120, PREFERRED);
	fake[PANEL].modes[1] = make_mode(3456, 2160, 60, DRM_MODE_TYPE_DRIVER);
	fake[PANEL].modes[2] = make_mode(1920, 1080, 60, DRM_MODE_TYPE_DRIVER);
	fake[PANEL].modes_len = 3;
	fake[PANEL].mm_height = 216;
}
static void panel_shown(void) {
	fake[PANEL].modes[0] = make_mode(3456, 2234, 120, PREFERRED);
	fake[PANEL].modes[1] = make_mode(3456, 2234, 60, DRM_MODE_TYPE_DRIVER);
	fake[PANEL].modes[2] = make_mode(1920, 1080, 60, DRM_MODE_TYPE_DRIVER);
	fake[PANEL].modes_len = 3;
	fake[PANEL].mm_height = 223;
}

int main(void) {
	wlr_log_init(WLR_ERROR, NULL);
	struct wl_display *display = wl_display_create();
	struct wlr_session session = {
		.active = true,
		.event_loop = wl_display_get_event_loop(display),
	};
	static const struct wlr_backend_impl impl = {0};
	wlr_backend_init(&drm.backend, &impl);
	drm.name = "/dev/dri/fake";
	drm.fd = -1;
	drm.session = &session;
	wl_list_init(&drm.connectors);
	struct wl_listener new_output = { .notify = handle_new_output };
	wl_signal_add(&drm.backend.events.new_output, &new_output);

	panel_hidden();
	fake[PANEL].connection = DRM_MODE_CONNECTED;
	fake[MONITOR].modes[0] = make_mode(2560, 1440, 165, PREFERRED);
	fake[MONITOR].modes[1] = make_mode(1920, 1080, 60, DRM_MODE_TYPE_DRIVER);
	fake[MONITOR].modes_len = 2;
	fake[MONITOR].mm_height = 390;
	fake[MONITOR].connection = DRM_MODE_CONNECTED;

	scan_drm_connectors(&drm, NULL);
	assert(new_outputs == 2);
	struct wlr_output *panel = outputs[PANEL], *monitor = outputs[MONITOR];
	struct wlr_output_mode *hidden = find(panel, 3456, 2160);
	struct wlr_output_mode *shared = find(panel, 1920, 1080);
	struct wlr_output_mode *external = find(monitor, 2560, 1440);
	assert(wl_list_length(&panel->modes) == 3 && hidden->preferred);
	panel->current_mode = hidden;
	monitor->current_mode = external;

	// A hotplug event which changes nothing
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 3456, 2160) == hidden && panel->modes.next == &hidden->link);
	assert(watches[PANEL].requests == 0 && watches[MONITOR].requests == 0);

	// The panel offers other modes, the current one is gone
	panel_shown();
	scan_drm_connectors(&drm, NULL);
	struct wlr_output_mode *shown = find(panel, 3456, 2234);
	assert(shown != NULL && shown->preferred);
	assert(shown->refresh > 119000 && shown->refresh < 121000);
	assert(wl_list_length(&panel->modes) == 3);
	assert(panel->modes.next == &shown->link);
	assert(find(panel, 3456, 2160) == NULL);
	assert(find(panel, 1920, 1080) == shared);
	assert(panel->phys_height == 223);
	assert(watches[PANEL].requests == 1 && watches[PANEL].requested == shown);
	// The backend leaves the mode to the compositor, and what it uses is valid
	assert(panel->current_mode == hidden && hidden->height == 2160);

	// Same output, and the other one was left alone
	assert(new_outputs == 2);
	assert(watches[PANEL].destroyed == 0 && watches[MONITOR].destroyed == 0);
	assert(watches[MONITOR].requests == 0);
	assert(find(monitor, 2560, 1440) == external);
	assert(wl_list_length(&monitor->modes) == 2);

	// Further events without a change don't ask again
	scan_drm_connectors(&drm, NULL);
	assert(watches[PANEL].requests == 1);

	// And back: the mode is the one from before
	panel->current_mode = shown;
	panel_hidden();
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 3456, 2160) == hidden);
	assert(find(panel, 3456, 2234) == NULL);
	assert(watches[PANEL].requests == 2 && watches[PANEL].requested == hidden);
	assert(panel->phys_height == 216);

	// More modes with the same preferred one: the compositor is told, with
	// the mode in use
	panel->current_mode = shared;
	fake[PANEL].modes[3] = make_mode(1280, 800, 60, DRM_MODE_TYPE_DRIVER);
	fake[PANEL].modes_len = 4;
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 1280, 800) != NULL);
	assert(watches[PANEL].requests == 3 && watches[PANEL].requested == shared);

	// The same with a custom mode
	panel->current_mode = NULL;
	panel->enabled = true;
	panel->width = 1000;
	fake[PANEL].modes_len = 3;
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 1280, 800) == NULL);
	assert(watches[PANEL].requests == 4 && watches[PANEL].requested == NULL);
	assert(watches[PANEL].custom_width == 1000);

	// And while it is off
	panel->enabled = false;
	fake[PANEL].modes_len = 4;
	scan_drm_connectors(&drm, NULL);
	assert(watches[PANEL].requests == 5 && watches[PANEL].requested == hidden);
	panel->current_mode = hidden;

	// A mode the compositor added stays, also after the kernel offered the
	// same one for a while
	drmModeModeInfo own = make_mode(1600, 900, 60, DRM_MODE_TYPE_USERDEF);
	struct wlr_output_mode *added = wlr_drm_connector_add_mode(panel, &own);
	assert(added != NULL);
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 1600, 900) == added && watches[PANEL].requests == 5);
	fake[PANEL].modes[4] = make_mode(1600, 900, 60, DRM_MODE_TYPE_DRIVER);
	fake[PANEL].modes_len = 5;
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 1600, 900) == added);
	assert(wl_list_length(&panel->modes) == 5);
	fake[PANEL].modes_len = 4;
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 1600, 900) == added);
	assert(wlr_drm_connector_add_mode(panel, &own) == added);
	assert(watches[PANEL].requests == 5);

	// Another preferred mode while the current one is still offered
	fake[MONITOR].modes[0].type = DRM_MODE_TYPE_DRIVER;
	fake[MONITOR].modes[1].type = PREFERRED;
	scan_drm_connectors(&drm, NULL);
	assert(find(monitor, 2560, 1440) == external && !external->preferred);
	assert(watches[MONITOR].requests == 1);
	assert(watches[MONITOR].requested == find(monitor, 1920, 1080));

	// The mode in use becomes the preferred one
	fake[MONITOR].modes[0].type = PREFERRED;
	fake[MONITOR].modes[1].type = DRM_MODE_TYPE_DRIVER;
	scan_drm_connectors(&drm, NULL);
	assert(external->preferred && watches[MONITOR].requests == 2);
	assert(watches[MONITOR].requested == external);

	// An event for one connector doesn't look at the other
	panel_shown();
	struct wlr_device_hotplug_event event = { .connector_id = MONITOR + 1 };
	scan_drm_connectors(&drm, &event);
	assert(find(panel, 3456, 2234) == NULL);

	// A connected connector without modes keeps what is known
	fake[PANEL].modes_len = 0;
	scan_drm_connectors(&drm, NULL);
	assert(find(panel, 3456, 2160) == hidden);
	assert(watches[PANEL].requests == 5);

	// Unplugging still destroys the output, withdrawn modes included
	panel_shown();
	scan_drm_connectors(&drm, NULL);
	fake[PANEL].connection = DRM_MODE_DISCONNECTED;
	scan_drm_connectors(&drm, NULL);
	assert(watches[PANEL].destroyed == 1 && watches[MONITOR].destroyed == 0);
	fake[PANEL].connection = DRM_MODE_CONNECTED;
	scan_drm_connectors(&drm, NULL);
	assert(new_outputs == 3);
	assert(wl_list_length(&outputs[PANEL]->modes) == 3);

	struct wlr_drm_connector *conn, *tmp;
	wl_list_for_each_safe(conn, tmp, &drm.connectors, link) {
		destroy_drm_connector(conn);
	}
	wl_list_remove(&new_output.link);
	wl_display_destroy(display);
	printf("drm hotplug modes: OK\n");
	return 0;
}
