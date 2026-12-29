/*
 * PsArdai — watches ardaid through its client socket and opens the Mod+A window.
 *
 * One instance is shared by the whole app: the header button and the ardai page both
 * listen to its "changed" signal.
 */
#ifndef PS_ARDAI_H
#define PS_ARDAI_H

#include <glib-object.h>

G_BEGIN_DECLS

#define PS_TYPE_ARDAI (ps_ardai_get_type())
G_DECLARE_FINAL_TYPE(PsArdai, ps_ardai, PS, ARDAI, GObject)

enum ps_ardai_state {
	PS_ARDAI_UNKNOWN,  /* not checked yet */
	PS_ARDAI_STOPPED,  /* socket missing or refused */
	PS_ARDAI_RUNNING,
};

PsArdai *ps_ardai_get_default(void);

enum ps_ardai_state ps_ardai_get_state(PsArdai *self);
gboolean ps_ardai_get_busy(PsArdai *self);
int ps_ardai_get_pending(PsArdai *self);

/* checks the socket now instead of waiting for the next poll */
void ps_ardai_refresh(PsArdai *self);

/* starts ardai-popup; FALSE with error set when it is not installed or cannot start */
gboolean ps_ardai_open(PsArdai *self, GError **error);

/* TRUE when the ardai-popup binary is in PATH */
gboolean ps_ardai_has_popup(void);

G_END_DECLS

#endif
