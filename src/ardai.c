/*
 * PsArdai — see ardai.h.
 *
 * Every few seconds it connects to ardaid's socket, sends {"op":"status"} and reads one line.
 * Everything runs on the main loop with async GIO calls; a check that is still running when
 * the next tick comes is not doubled.
 */
#include "ardai.h"

#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <string.h>

#include "ardai_status.h"

#define POLL_SECONDS 5
#define POPUP_BIN "ardai-popup"

struct _PsArdai {
	GObject parent;
	enum ps_ardai_state state;
	gboolean busy;
	int pending;
	gboolean checking;
	guint timer;
	GCancellable *cancel;
};

G_DEFINE_FINAL_TYPE(PsArdai, ps_ardai, G_TYPE_OBJECT)

enum { SIG_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

/* state of one check, freed when it ends */
struct check {
	PsArdai *self;
	GSocketConnection *conn;
	GDataInputStream *in;
};

static void
set_state(PsArdai *self, enum ps_ardai_state state, gboolean busy, int pending)
{
	if (self->state == state && self->busy == busy && self->pending == pending)
		return;
	self->state = state;
	self->busy = busy;
	self->pending = pending;
	g_signal_emit(self, signals[SIG_CHANGED], 0);
}

static void
check_end(struct check *c, enum ps_ardai_state state, gboolean busy, int pending)
{
	PsArdai *self = c->self;

	if (c->conn)
		g_io_stream_close_async(G_IO_STREAM(c->conn), G_PRIORITY_DEFAULT, NULL, NULL,
					NULL);
	g_clear_object(&c->in);
	g_clear_object(&c->conn);
	g_free(c);
	self->checking = FALSE;
	set_state(self, state, busy, pending);
	g_object_unref(self);
}

static void
on_line(GObject *src, GAsyncResult *res, gpointer data)
{
	struct check *c = data;
	struct ardai_status st = { 0 };
	g_autoptr(GError) err = NULL;
	g_autofree char *line = NULL;

	line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res, NULL,
							 &err);
	if (g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		check_end(c, c->self->state, c->self->busy, c->self->pending);
		return;
	}
	/* an answer we cannot read still means ardaid is listening */
	if (line && ardai_status_parse(line, &st) == 0)
		check_end(c, PS_ARDAI_RUNNING, st.busy, st.pending);
	else
		check_end(c, PS_ARDAI_RUNNING, FALSE, 0);
}

static void
on_written(GObject *src, GAsyncResult *res, gpointer data)
{
	struct check *c = data;
	g_autoptr(GError) err = NULL;

	if (!g_output_stream_write_all_finish(G_OUTPUT_STREAM(src), res, NULL, &err)) {
		check_end(c, PS_ARDAI_RUNNING, FALSE, 0);
		return;
	}
	c->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(c->conn)));
	g_data_input_stream_read_line_async(c->in, G_PRIORITY_DEFAULT, c->self->cancel,
					    on_line, c);
}

static void
on_connected(GObject *src, GAsyncResult *res, gpointer data)
{
	static const char req[] = "{\"op\":\"status\"}\n";
	struct check *c = data;
	g_autoptr(GError) err = NULL;

	c->conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, &err);
	if (!c->conn) {
		gboolean cancelled = g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);

		check_end(c, cancelled ? c->self->state : PS_ARDAI_STOPPED, FALSE, 0);
		return;
	}
	g_output_stream_write_all_async(g_io_stream_get_output_stream(G_IO_STREAM(c->conn)),
					req, sizeof(req) - 1, G_PRIORITY_DEFAULT,
					c->self->cancel, on_written, c);
}

void
ps_ardai_refresh(PsArdai *self)
{
	g_autoptr(GSocketClient) client = NULL;
	g_autoptr(GSocketAddress) addr = NULL;
	struct check *c;
	char path[512];

	if (self->checking)
		return;
	ardai_socket_path(path, sizeof(path));
	if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
		set_state(self, PS_ARDAI_STOPPED, FALSE, 0);
		return;
	}
	self->checking = TRUE;
	c = g_new0(struct check, 1);
	c->self = g_object_ref(self);
	client = g_socket_client_new();
	g_socket_client_set_timeout(client, 2);
	addr = g_unix_socket_address_new(path);
	g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), self->cancel,
				      on_connected, c);
}

/* --- one-off requests ------------------------------------------------------ */

struct ask {
	char *request;
	GCancellable *cancel;
	PsArdaiAnswer done;
	gpointer data;
	GSocketConnection *conn;
	GDataInputStream *in;
};

static void
ask_end(struct ask *a, const char *line)
{
	if (!g_cancellable_is_cancelled(a->cancel))
		a->done(line, a->data);
	if (a->conn)
		g_io_stream_close_async(G_IO_STREAM(a->conn), G_PRIORITY_DEFAULT, NULL, NULL,
					NULL);
	g_clear_object(&a->in);
	g_clear_object(&a->conn);
	g_clear_object(&a->cancel);
	g_free(a->request);
	g_free(a);
}

static void
ask_on_line(GObject *src, GAsyncResult *res, gpointer data)
{
	struct ask *a = data;
	g_autofree char *line = NULL;

	line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res, NULL,
							 NULL);
	ask_end(a, line);
}

static void
ask_on_written(GObject *src, GAsyncResult *res, gpointer data)
{
	struct ask *a = data;

	if (!g_output_stream_write_all_finish(G_OUTPUT_STREAM(src), res, NULL, NULL)) {
		ask_end(a, NULL);
		return;
	}
	a->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(a->conn)));
	/* the jobs and units replies can be long */
	g_buffered_input_stream_set_buffer_size(G_BUFFERED_INPUT_STREAM(a->in), 64 * 1024);
	g_data_input_stream_read_line_async(a->in, G_PRIORITY_DEFAULT, a->cancel, ask_on_line,
					    a);
}

static void
ask_on_connected(GObject *src, GAsyncResult *res, gpointer data)
{
	struct ask *a = data;

	a->conn = g_socket_client_connect_finish(G_SOCKET_CLIENT(src), res, NULL);
	if (!a->conn) {
		ask_end(a, NULL);
		return;
	}
	g_output_stream_write_all_async(g_io_stream_get_output_stream(G_IO_STREAM(a->conn)),
					a->request, strlen(a->request), G_PRIORITY_DEFAULT,
					a->cancel, ask_on_written, a);
}

void
ps_ardai_ask(const char *request, GCancellable *cancel, PsArdaiAnswer done, gpointer data)
{
	g_autoptr(GSocketClient) client = NULL;
	g_autoptr(GSocketAddress) addr = NULL;
	struct ask *a = g_new0(struct ask, 1);
	char path[512];

	a->request = g_strconcat(request, "\n", NULL);
	a->cancel = cancel ? g_object_ref(cancel) : g_cancellable_new();
	a->done = done;
	a->data = data;
	ardai_socket_path(path, sizeof(path));
	client = g_socket_client_new();
	g_socket_client_set_timeout(client, 3);
	addr = g_unix_socket_address_new(path);
	g_socket_client_connect_async(client, G_SOCKET_CONNECTABLE(addr), a->cancel,
				      ask_on_connected, a);
}

static gboolean
on_tick(gpointer data)
{
	ps_ardai_refresh(PS_ARDAI(data));
	return G_SOURCE_CONTINUE;
}

gboolean
ps_ardai_has_popup(void)
{
	g_autofree char *bin = g_find_program_in_path(POPUP_BIN);

	return bin != NULL;
}

gboolean
ps_ardai_open(PsArdai *self, GError **error)
{
	g_autoptr(GSubprocessLauncher) l = NULL;
	g_autoptr(GSubprocess) p = NULL;

	if (!ps_ardai_has_popup()) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			    "ardai-popup is not installed");
		return FALSE;
	}
	l = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_SILENCE |
				      G_SUBPROCESS_FLAGS_STDERR_SILENCE);
	g_subprocess_launcher_unsetenv(l, "DESKTOP_STARTUP_ID");
	p = g_subprocess_launcher_spawn(l, error, POPUP_BIN, NULL);
	if (!p)
		return FALSE;
	/* the popup outlives us if it wants to; we only reap it */
	g_subprocess_wait_async(p, NULL, NULL, NULL);
	ps_ardai_refresh(self);
	return TRUE;
}

enum ps_ardai_state
ps_ardai_get_state(PsArdai *self)
{
	return self->state;
}

gboolean
ps_ardai_get_busy(PsArdai *self)
{
	return self->busy;
}

int
ps_ardai_get_pending(PsArdai *self)
{
	return self->pending;
}

static void
ps_ardai_dispose(GObject *obj)
{
	PsArdai *self = PS_ARDAI(obj);

	g_cancellable_cancel(self->cancel);
	g_clear_handle_id(&self->timer, g_source_remove);
	G_OBJECT_CLASS(ps_ardai_parent_class)->dispose(obj);
}

static void
ps_ardai_finalize(GObject *obj)
{
	PsArdai *self = PS_ARDAI(obj);

	g_clear_object(&self->cancel);
	G_OBJECT_CLASS(ps_ardai_parent_class)->finalize(obj);
}

static void
ps_ardai_class_init(PsArdaiClass *klass)
{
	GObjectClass *oc = G_OBJECT_CLASS(klass);

	oc->dispose = ps_ardai_dispose;
	oc->finalize = ps_ardai_finalize;
	signals[SIG_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass),
					    G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
					    G_TYPE_NONE, 0);
}

static void
ps_ardai_init(PsArdai *self)
{
	self->state = PS_ARDAI_UNKNOWN;
	self->cancel = g_cancellable_new();
	self->timer = g_timeout_add_seconds(POLL_SECONDS, on_tick, self);
	ps_ardai_refresh(self);
}

PsArdai *
ps_ardai_get_default(void)
{
	static PsArdai *def;

	if (!def)
		def = g_object_new(PS_TYPE_ARDAI, NULL);
	return def;
}
