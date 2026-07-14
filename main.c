#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define STATE_REL_PATH "/xrandr-watch/state.csv"

struct output_state {
	char name[128];
	Connection connection;
	RROutput output;
	RRCrtc crtc;
	int x;
	int y;
	int width;
	int height;
};

struct mode_choice {
	RRMode id;
	int width;
	int height;
	double rate;
};

static Display *dpy;
static Window root;
static int rr_event_base;
static int rr_error_base;

static int starts_with(const char *s, const char *prefix) {
	return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int is_edp_output(const char *name) {
	return starts_with(name, "eDP");
}

static const char *conn_name(Connection c) {
	switch (c) {
	case RR_Connected:
		return "connected";
	case RR_Disconnected:
		return "disconnected";
	case RR_UnknownConnection:
	default:
		return "unknown";
	}
}

static double mode_rate(const XRRModeInfo *m) {
	if (m->hTotal == 0 || m->vTotal == 0) {
		return 0.0;
	}

	return (double)m->dotClock / ((double)m->hTotal * (double)m->vTotal);
}

static char *state_path(void) {
	const char *xdg;
	const char *home;
	char *path;
	size_t n;

	xdg = getenv("XDG_DATA_HOME");

	if (xdg && xdg[0]) {
		n = strlen(xdg) + sizeof(STATE_REL_PATH);
		path = malloc(n);
		if (!path) {
			return NULL;
		}

		snprintf(path, n, "%s%s", xdg, STATE_REL_PATH);
		return path;
	}

	home = getenv("HOME");
	if (!home || !home[0]) {
		return NULL;
	}

	n = strlen(home) + strlen("/.local/share") + sizeof(STATE_REL_PATH);
	path = malloc(n);
	if (!path) {
		return NULL;
	}

	snprintf(path, n, "%s/.local/share%s", home, STATE_REL_PATH);
	return path;
}

static void ensure_state_dir(void) {
	char *path;
	char cmd[1024];
	char *slash;

	path = state_path();
	if (!path) {
		return;
	}

	slash = strrchr(path, '/');
	if (slash) {
		*slash = '\0';
		snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", path);
		system(cmd);
	}

	free(path);
}

static int get_outputs(struct output_state *states, int max_states) {
	XRRScreenResources *res;
	XRROutputInfo *out;
	XRRCrtcInfo *crtc;
	int i;
	int n;

	/* Hotplug output changes are not guaranteed to refresh Xlib's current cache. */
	res = XRRGetScreenResources(dpy, root);
	if (!res) {
		return 0;
	}

	n = 0;

	for (i = 0; i < res->noutput && n < max_states; i++) {
		out = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (!out) {
			continue;
		}

		memset(&states[n], 0, sizeof(states[n]));
		snprintf(states[n].name, sizeof(states[n].name), "%s", out->name);
		states[n].connection = out->connection;
		states[n].output = res->outputs[i];
		states[n].crtc = out->crtc;

		if (out->crtc) {
			crtc = XRRGetCrtcInfo(dpy, res, out->crtc);
			if (crtc) {
				states[n].x = crtc->x;
				states[n].y = crtc->y;
				states[n].width = crtc->width;
				states[n].height = crtc->height;
				XRRFreeCrtcInfo(crtc);
			}
		}

		n++;
		XRRFreeOutputInfo(out);
	}

	XRRFreeScreenResources(res);
	return n;
}

static void save_state(void) {
	struct output_state states[64];
	char *path;
	FILE *f;
	int i;
	int n;

	ensure_state_dir();

	path = state_path();
	if (!path) {
		return;
	}

	f = fopen(path, "w");
	if (!f) {
		free(path);
		return;
	}

	n = get_outputs(states, 64);

	for (i = 0; i < n; i++) {
		fprintf(
			f,
			"%s,%s,%dx%d+%d+%d\n",
			states[i].name,
			conn_name(states[i].connection),
			states[i].width,
			states[i].height,
			states[i].x,
			states[i].y
		);
	}

	fclose(f);
	free(path);
}

static int find_edp(
	XRRScreenResources *res,
	RROutput *output,
	XRROutputInfo **out_info,
	XRRCrtcInfo **crtc_info
);

static RRCrtc find_edp_crtc(XRRScreenResources *res) {
	RROutput edp_output = None;
	XRROutputInfo *edp_out = NULL;
	XRRCrtcInfo *crtc = NULL;
	RRCrtc edp_crtc;

	if (!find_edp(res, &edp_output, &edp_out, &crtc)) {
		return None;
	}

	(void)edp_output;

	edp_crtc = edp_out->crtc;

	XRRFreeOutputInfo(edp_out);
	if (crtc) {
		XRRFreeCrtcInfo(crtc);
	}

	return edp_crtc;
}

static RRCrtc first_available_crtc(
	XRRScreenResources *res,
	XRROutputInfo *out
) {
	RRCrtc edp_crtc;
	int i;

	edp_crtc = find_edp_crtc(res);

	if (out->ncrtc > 0) {
		for (i = 0; i < out->ncrtc; i++) {
			if (out->crtcs[i] == edp_crtc) {
				continue;
			}

			return out->crtcs[i];
		}
	}

	if (res->ncrtc > 0) {
		for (i = 0; i < res->ncrtc; i++) {
			if (res->crtcs[i] == edp_crtc) {
				continue;
			}

			return res->crtcs[i];
		}
	}

	return None;
}

static int find_best_mode(
	XRRScreenResources *res,
	XRROutputInfo *out,
	struct mode_choice *choice
) {
	int i;
	int j;
	int area;
	int best_area;
	double rate;

	memset(choice, 0, sizeof(*choice));
	best_area = -1;

	for (i = 0; i < out->nmode; i++) {
		for (j = 0; j < res->nmode; j++) {
			if (res->modes[j].id != out->modes[i]) {
				continue;
			}

			area = res->modes[j].width * res->modes[j].height;
			rate = mode_rate(&res->modes[j]);

			if (
				area > best_area ||
				(area == best_area && rate > choice->rate)
			) {
				best_area = area;
				choice->id = res->modes[j].id;
				choice->width = res->modes[j].width;
				choice->height = res->modes[j].height;
				choice->rate = rate;
			}
		}
	}

	return choice->id != None;
}

static void sync_screen_size(void) {
	XRRScreenResources *res;
	XRRCrtcInfo *crtc;
	int i;
	int min_x;
	int min_y;
	int max_x;
	int max_y;
	int width;
	int height;
	int mm_width;
	int mm_height;

	res = XRRGetScreenResourcesCurrent(dpy, root);
	if (!res) {
		return;
	}

	min_x = 0;
	min_y = 0;
	max_x = 0;
	max_y = 0;

	for (i = 0; i < res->noutput; i++) {
		if (!res->outputs[i]) {
			continue;
		}

		XRROutputInfo *out = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (!out) {
			continue;
		}

		if (out->crtc) {
			crtc = XRRGetCrtcInfo(dpy, res, out->crtc);
		} else {
			crtc = NULL;
		}

		XRRFreeOutputInfo(out);

		if (!crtc) {
			continue;
		}

		if (crtc->mode != None) {
			int crtc_right;
			int crtc_bottom;

			crtc_right = crtc->x + (int)crtc->width;
			crtc_bottom = crtc->y + (int)crtc->height;

			if (crtc->x < min_x) {
				min_x = crtc->x;
			}

			if (crtc->y < min_y) {
				min_y = crtc->y;
			}

			if (crtc_right > max_x) {
				max_x = crtc_right;
			}

			if (crtc_bottom > max_y) {
				max_y = crtc_bottom;
			}
		}

		XRRFreeCrtcInfo(crtc);
	}

	width = max_x - min_x;
	height = max_y - min_y;
	if (width <= 0 || height <= 0) {
		XRRFreeScreenResources(res);
		return;
	}

	mm_width = DisplayWidthMM(dpy, DefaultScreen(dpy));
	mm_height = DisplayHeightMM(dpy, DefaultScreen(dpy));
	XRRSetScreenSize(dpy, root, width, height, mm_width, mm_height);
	XSync(dpy, False);

	XRRFreeScreenResources(res);
}

static int find_output(
	XRRScreenResources *res,
	const char *name,
	RROutput *output,
	XRROutputInfo **out_info
) {
	XRROutputInfo *out;
	int i;

	for (i = 0; i < res->noutput; i++) {
		out = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (!out) {
			continue;
		}

		if (strcmp(out->name, name) == 0) {
			*output = res->outputs[i];
			*out_info = out;
			return 1;
		}

		XRRFreeOutputInfo(out);
	}

	return 0;
}

static int find_edp(
	XRRScreenResources *res,
	RROutput *output,
	XRROutputInfo **out_info,
	XRRCrtcInfo **crtc_info
) {
	XRROutputInfo *out;
	XRRCrtcInfo *crtc;
	int i;

	for (i = 0; i < res->noutput; i++) {
		out = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		if (!out) {
			continue;
		}

		if (is_edp_output(out->name) && out->connection == RR_Connected) {
			crtc = NULL;

			if (out->crtc) {
				crtc = XRRGetCrtcInfo(dpy, res, out->crtc);
			}

			*output = res->outputs[i];
			*out_info = out;
			*crtc_info = crtc;
			return 1;
		}

		XRRFreeOutputInfo(out);
	}

	return 0;
}

static Status set_crtc(
	XRRScreenResources *res,
	RRCrtc crtc,
	int x,
	int y,
	RRMode mode,
	Rotation rotation,
	RROutput *outputs,
	int noutputs
) {
	Status st;

	if (crtc == find_edp_crtc(res)) {
		fprintf(stderr, "refusing to mutate eDP crtc\n");
		return 0;
	}

	st = XRRSetCrtcConfig(
		dpy,
		res,
		crtc,
		CurrentTime,
		x,
		y,
		mode,
		rotation,
		outputs,
		noutputs
	);

	XSync(dpy, False);
	return st;
}

static int off_output_name(const char *name) {
	XRRScreenResources *res;
	XRROutputInfo *out;
	RROutput output;
	Status st;

	res = XRRGetScreenResources(dpy, root);
	if (!res) {
		return 0;
	}

	if (!find_output(res, name, &output, &out)) {
		XRRFreeScreenResources(res);
		return 0;
	}

	if (out->crtc) {
		st = set_crtc(res, out->crtc, 0, 0, None, RR_Rotate_0, NULL, 0);
	} else {
		st = RRSetConfigSuccess;
	}

	if (st == RRSetConfigSuccess) {
		sync_screen_size();
	}

	XRRFreeOutputInfo(out);
	XRRFreeScreenResources(res);

	return st == RRSetConfigSuccess;
}

static int enable_output_name(const char *name, int x, int y) {
	XRRScreenResources *res;
	XRROutputInfo *out;
	RROutput output;
	RRCrtc crtc;
	struct mode_choice choice;
	Status st;

	res = XRRGetScreenResources(dpy, root);
	if (!res) {
		return 0;
	}

	if (!find_output(res, name, &output, &out)) {
		XRRFreeScreenResources(res);
		return 0;
	}

	if (out->connection != RR_Connected) {
		XRRFreeOutputInfo(out);
		XRRFreeScreenResources(res);
		return 0;
	}

	if (!find_best_mode(res, out, &choice)) {
		XRRFreeOutputInfo(out);
		XRRFreeScreenResources(res);
		return 0;
	}

	crtc = out->crtc ? out->crtc : first_available_crtc(res, out);
	if (!crtc) {
		XRRFreeOutputInfo(out);
		XRRFreeScreenResources(res);
		return 0;
	}

	st = set_crtc(
		res,
		crtc,
		x,
		y,
		choice.id,
		RR_Rotate_0,
		&output,
		1
	);

	if (st == RRSetConfigSuccess) {
		sync_screen_size();
	}

	XRRFreeOutputInfo(out);
	XRRFreeScreenResources(res);

	return st == RRSetConfigSuccess;
}

static int enable_output_right_of_edp(const char *name) {
	XRRScreenResources *res;
	XRROutputInfo *edp_out;
	XRRCrtcInfo *edp_crtc;
	RROutput edp_output;
	int x;
	int y;
	int ok;

	res = XRRGetScreenResourcesCurrent(dpy, root);
	if (!res) {
		return enable_output_name(name, 0, 0);
	}

	if (!find_edp(res, &edp_output, &edp_out, &edp_crtc)) {
		XRRFreeScreenResources(res);
		return enable_output_name(name, 0, 0);
	}

	x = 0;
	y = 0;

	if (edp_crtc) {
		x = edp_crtc->x + edp_crtc->width;
		y = edp_crtc->y;
	}

	if (edp_crtc) {
		XRRFreeCrtcInfo(edp_crtc);
	}

	XRRFreeOutputInfo(edp_out);
	XRRFreeScreenResources(res);

	ok = enable_output_name(name, x, y);
	return ok;
}

static int cmd_current(void) {
	struct output_state states[64];
	int i;
	int n;

	n = get_outputs(states, 64);

	for (i = 0; i < n; i++) {
		if (states[i].connection == RR_Connected && states[i].crtc) {
			printf(
				"%s %s %dx%d+%d+%d\n",
				states[i].name,
				conn_name(states[i].connection),
				states[i].width,
				states[i].height,
				states[i].x,
				states[i].y
			);
		} else {
			printf("%s %s -\n", states[i].name, conn_name(states[i].connection));
		}
	}

	return 0;
}

static int cmd_off(void) {
	struct output_state states[64];
	int i;
	int n;

	n = get_outputs(states, 64);

	for (i = 0; i < n; i++) {
		if (
			states[i].connection == RR_Connected &&
			!is_edp_output(states[i].name)
		) {
			off_output_name(states[i].name);
		}
	}

	save_state();
	printf("off\n");
	return 0;
}

static int cmd_refresh(void) {
	struct output_state states[64];
	int i;
	int n;

	n = get_outputs(states, 64);

	for (i = 0; i < n; i++) {
		if (
			states[i].connection == RR_Connected &&
			!is_edp_output(states[i].name)
		) {
			off_output_name(states[i].name);
		}
	}

	sleep(1);

	n = get_outputs(states, 64);

	for (i = 0; i < n; i++) {
		if (states[i].connection == RR_Connected) {
			if (!is_edp_output(states[i].name)) {
				enable_output_right_of_edp(states[i].name);
			}
		}
	}

	save_state();
	printf("refreshed\n");
	return 0;
}

static int cmd_move(const char *name, const char *side, const char *ref_name) {
	XRRScreenResources *res;
	XRROutputInfo *out;
	XRROutputInfo *ref_out;
	RROutput output;
	RROutput ref_output;
	XRRCrtcInfo *ref_crtc;
	XRRCrtcInfo *out_crtc;
	int x;
	int y;
	int ok;

	res = XRRGetScreenResourcesCurrent(dpy, root);
	if (!res) {
		fprintf(stderr, "could not read screen resources\n");
		return 1;
	}

	if (!find_output(res, name, &output, &out)) {
		fprintf(stderr, "unknown output: %s\n", name);
		XRRFreeScreenResources(res);
		return 1;
	}

	if (out->connection != RR_Connected) {
		fprintf(stderr, "not connected: %s\n", name);
		XRRFreeOutputInfo(out);
		XRRFreeScreenResources(res);
		return 1;
	}

	if (ref_name) {
		if (!find_output(res, ref_name, &ref_output, &ref_out)) {
			fprintf(stderr, "unknown reference output: %s\n", ref_name);
			XRRFreeOutputInfo(out);
			XRRFreeScreenResources(res);
			return 1;
		}

		if (ref_out->connection != RR_Connected) {
			fprintf(stderr, "not connected: %s\n", ref_name);
			XRRFreeOutputInfo(ref_out);
			XRRFreeOutputInfo(out);
			XRRFreeScreenResources(res);
			return 1;
		}

		ref_crtc = ref_out->crtc ? XRRGetCrtcInfo(dpy, res, ref_out->crtc) : NULL;
	} else {
		if (!find_edp(res, &ref_output, &ref_out, &ref_crtc) || !ref_crtc) {
			fprintf(stderr, "no active eDP output\n");
			XRRFreeOutputInfo(out);
			XRRFreeScreenResources(res);
			return 1;
		}
	}

	if (!ref_crtc) {
		fprintf(stderr, "reference output is not active: %s\n", ref_name ? ref_name : "eDP");
		XRRFreeOutputInfo(ref_out);
		XRRFreeOutputInfo(out);
		XRRFreeScreenResources(res);
		return 1;
	}

	if (strcmp(side, "left") == 0) {
		if (!out->crtc) {
			fprintf(stderr, "output is not active: %s\n", name);
			XRRFreeCrtcInfo(ref_crtc);
			XRRFreeOutputInfo(ref_out);
			XRRFreeOutputInfo(out);
			XRRFreeScreenResources(res);
			return 1;
		}

		out_crtc = XRRGetCrtcInfo(dpy, res, out->crtc);
		if (!out_crtc) {
			fprintf(stderr, "could not read active output: %s\n", name);
			XRRFreeCrtcInfo(ref_crtc);
			XRRFreeOutputInfo(ref_out);
			XRRFreeOutputInfo(out);
			XRRFreeScreenResources(res);
			return 1;
		}

		x = ref_crtc->x - (int)out_crtc->width;
		y = ref_crtc->y;
	} else if (strcmp(side, "right") == 0) {
		if (!out->crtc) {
			fprintf(stderr, "output is not active: %s\n", name);
			XRRFreeCrtcInfo(ref_crtc);
			XRRFreeOutputInfo(ref_out);
			XRRFreeOutputInfo(out);
			XRRFreeScreenResources(res);
			return 1;
		}

		out_crtc = XRRGetCrtcInfo(dpy, res, out->crtc);
		if (!out_crtc) {
			fprintf(stderr, "could not read active output: %s\n", name);
			XRRFreeCrtcInfo(ref_crtc);
			XRRFreeOutputInfo(ref_out);
			XRRFreeOutputInfo(out);
			XRRFreeScreenResources(res);
			return 1;
		}

		x = ref_crtc->x + ref_crtc->width;
		y = ref_crtc->y;
	} else {
		fprintf(stderr, "invalid side: %s\n", side);
		XRRFreeCrtcInfo(ref_crtc);
		XRRFreeOutputInfo(ref_out);
		XRRFreeOutputInfo(out);
		XRRFreeScreenResources(res);
		return 2;
	}

	XRRFreeCrtcInfo(ref_crtc);
	XRRFreeOutputInfo(ref_out);
	ok = set_crtc(
		res,
		out->crtc,
		x,
		y,
		out_crtc->mode,
		out_crtc->rotation,
		out_crtc->outputs,
		out_crtc->noutput
	);

	XRRFreeCrtcInfo(out_crtc);
	XRRFreeOutputInfo(out);
	XRRFreeScreenResources(res);

	if (!ok) {
		fprintf(stderr, "move failed: %s\n", name);
		return 1;
	}

	sync_screen_size();

	save_state();
	printf("%s %s\n", name, side);
	return 0;
}

static int fill_snapshot(struct output_state *states, int max_states) {
	return get_outputs(states, max_states);
}

static Connection snapshot_conn(
	struct output_state *states,
	int n,
	const char *name
) {
	int i;

	for (i = 0; i < n; i++) {
		if (strcmp(states[i].name, name) == 0) {
			return states[i].connection;
		}
	}

	return RR_UnknownConnection;
}

static void daemon_reconcile(
	struct output_state *old_states,
	int old_n,
	struct output_state *new_states,
	int new_n
) {
	int i;
	Connection old_conn;

	for (i = 0; i < new_n; i++) {
		if (is_edp_output(new_states[i].name)) {
			continue;
		}

		old_conn = snapshot_conn(old_states, old_n, new_states[i].name);

		if (old_conn == new_states[i].connection) {
			continue;
		}

		if (new_states[i].connection == RR_Disconnected) {
			off_output_name(new_states[i].name);
			save_state();
		} else if (new_states[i].connection == RR_Connected) {
			if (!is_edp_output(new_states[i].name)) {
				enable_output_right_of_edp(new_states[i].name);
			}

			save_state();
		}
	}
}

static int cmd_daemon(void) {
	struct output_state old_states[64];
	struct output_state new_states[64];
	int old_n;
	int new_n;
	int xfd;
	struct pollfd pfd;
	XEvent ev;

	XRRSelectInput(
		dpy,
		root,
		RRScreenChangeNotifyMask |
			RROutputChangeNotifyMask |
			RRCrtcChangeNotifyMask
	);

	XSync(dpy, False);

	old_n = fill_snapshot(old_states, 64);
	save_state();

	xfd = ConnectionNumber(dpy);

	for (;;) {
		pfd.fd = xfd;
		pfd.events = POLLIN;
		pfd.revents = 0;

		if (poll(&pfd, 1, -1) <= 0) {
			continue;
		}

		while (XPending(dpy)) {
			XNextEvent(dpy, &ev);

			if (ev.type == rr_event_base + RRScreenChangeNotify) {
				XRRUpdateConfiguration(&ev);
			}
		}

		new_n = fill_snapshot(new_states, 64);
		daemon_reconcile(old_states, old_n, new_states, new_n);

		memcpy(old_states, new_states, sizeof(new_states));
		old_n = new_n;
	}

	return 0;
}

static void usage(const char *argv0) {
	fprintf(
		stderr,
		"usage:\n"
		"  %s daemon\n"
		"  %s refresh\n"
		"  %s off\n"
		"  %s move OUTPUT left|right [REF_OUTPUT]\n"
		"  %s current\n",
		argv0,
		argv0,
		argv0,
		argv0,
		argv0
	);
}

int main(int argc, char **argv) {
	int maj;
	int min;

	dpy = XOpenDisplay(NULL);
	if (!dpy) {
		fprintf(stderr, "could not open display\n");
		return 1;
	}

	root = DefaultRootWindow(dpy);

	if (!XRRQueryExtension(dpy, &rr_event_base, &rr_error_base)) {
		fprintf(stderr, "XRandR extension unavailable\n");
		XCloseDisplay(dpy);
		return 1;
	}

	if (!XRRQueryVersion(dpy, &maj, &min)) {
		fprintf(stderr, "could not query XRandR version\n");
		XCloseDisplay(dpy);
		return 1;
	}

	if (argc < 2) {
		usage(argv[0]);
		XCloseDisplay(dpy);
		return 2;
	}

	if (strcmp(argv[1], "current") == 0) {
		return cmd_current();
	}

	if (strcmp(argv[1], "off") == 0) {
		return cmd_off();
	}

	if (strcmp(argv[1], "refresh") == 0) {
		return cmd_refresh();
	}

	if (strcmp(argv[1], "move") == 0) {
		if (argc != 4 && argc != 5) {
			usage(argv[0]);
			XCloseDisplay(dpy);
			return 2;
		}

		return cmd_move(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
	}

	if (strcmp(argv[1], "daemon") == 0) {
		return cmd_daemon();
	}

	usage(argv[0]);
	XCloseDisplay(dpy);
	return 2;
}
