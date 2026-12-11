// OS-owned contextual mini-dash snapshots. GPL-2.0-or-later.
#include <string.h>
#include "context_tab.h"
#include "loader.h"
#include "loader_int.h"

static struct prog *owner;
static struct pin_context_tab snapshot;
static struct pin_context_event pending;
static int queued;

static int foreground(struct prog *p)
{
    // Check identity before dereferencing the retained owner pointer. Loader
    // teardown calls owner_gone before freeing/reusing the program slot.
    return p && cur == p && p->state == PROG_RUNNING &&
           p->slot == SLOT_GAME && loader_front(0) == SLOT_GAME;
}
static void reset(void)
{
    owner = 0;
    memset(&snapshot, 0, sizeof snapshot);
    memset(&pending, 0, sizeof pending);
    queued = 0;
}
static int valid(const struct pin_context_tab *t)
{
    if (t->size != sizeof *t || t->flags & ~PIN_CONTEXT_TAB_F_LIVE ||
        t->count > PIN_CONTEXT_TAB_MAX_ROWS || !t->title[0] ||
        !memchr(t->title, 0, sizeof t->title)) return 0;
    for (uint32_t i = 0; i < t->count; i++) {
        const struct pin_context_row *r = &t->rows[i];
        if (r->type < PIN_CONTEXT_INFO || r->type > PIN_CONTEXT_CHOICE ||
            r->flags & ~(PIN_CONTEXT_ROW_F_DISABLED | PIN_CONTEXT_ROW_F_ON | PIN_CONTEXT_ROW_F_DANGER | PIN_CONTEXT_CHOICE_MASK) ||
            !r->label[0] || !memchr(r->label, 0, sizeof r->label) ||
            !memchr(r->value, 0, sizeof r->value) ||
            (r->type != PIN_CONTEXT_TOGGLE && (r->flags & PIN_CONTEXT_ROW_F_ON))) return 0;
        if(r->type==PIN_CONTEXT_CHOICE){
            unsigned n=pin_context_choice_count(r->value);
            if(!n||PIN_CONTEXT_CHOICE_SELECTED(r->flags)>=n)return 0;
        }else if(r->flags&PIN_CONTEXT_CHOICE_MASK)return 0;
        if (r->type == PIN_CONTEXT_INFO) {
            if (r->id) return 0;
        } else {
            if (!r->id) return 0;
            for (uint32_t j = 0; j < i; j++)
                if (t->rows[j].id == r->id) return 0;
        }
    }
    return 1;
}
int context_tab_publish(struct prog *p, const struct pin_context_tab *tab)
{
    if (!foreground(p)) return PIN_E_ACCES;
    if (!tab || tab->size != sizeof *tab) return PIN_E_INVAL;
    // Validate and commit one bounded copy; never retain application storage.
    struct pin_context_tab next;
    memcpy(&next, tab, sizeof next);
    if (!valid(&next)) return PIN_E_INVAL;
    if (owner != p) reset();
    owner = p;
    memset(&snapshot, 0, sizeof snapshot);
    snapshot.size = sizeof snapshot;
    snapshot.flags = next.flags;
    snapshot.count = next.count;
    memcpy(snapshot.title, next.title, sizeof snapshot.title);
    memcpy(snapshot.rows, next.rows, next.count * sizeof next.rows[0]);
    // A new snapshot must not erase a user action already accepted from an
    // earlier snapshot, even if that row has disappeared or changed state.
    return 0;
}
int context_tab_take(struct prog *p, struct pin_context_event *out)
{
    if (!foreground(p) || p != owner) return PIN_E_ACCES;
    if (!out || out->size != sizeof *out) return PIN_E_INVAL;
    if (!queued) return 0;
    *out = pending;
    memset(&pending, 0, sizeof pending);
    queued = 0;
    return 1;
}
int context_tab_clear(struct prog *p)
{
    if (!foreground(p) || (owner && p != owner)) return PIN_E_ACCES;
    reset();
    return 0;
}
void context_tab_owner_gone(struct prog *p)
{
    if (p && p == owner) reset();
}
const struct pin_context_tab *context_tab_visible(void)
{
    return owner && foreground(owner) ? &snapshot : 0;
}
int context_tab_live(struct prog *p)
{
    return p && p == owner && foreground(p) &&
           !!(snapshot.flags & PIN_CONTEXT_TAB_F_LIVE);
}
int context_tab_select(uint32_t id)
{
    if (!id || queued || !context_tab_visible()) return 0;
    for (uint32_t i = 0; i < snapshot.count; i++) {
        const struct pin_context_row *r = &snapshot.rows[i];
        if (r->id != id || (r->type == PIN_CONTEXT_INFO || r->type == PIN_CONTEXT_CHOICE) ||
            (r->flags & PIN_CONTEXT_ROW_F_DISABLED)) continue;
        pending.size = sizeof pending;
        pending.id = id;
        pending.value = r->type == PIN_CONTEXT_TOGGLE ? !(r->flags & PIN_CONTEXT_ROW_F_ON) : 1;
        queued = 1;
        return 1;
    }
    return 0;
}

int context_tab_select_choice(uint32_t id,uint32_t index)
{
    if(!id||queued||!context_tab_visible())return 0;
    for(uint32_t i=0;i<snapshot.count;i++){
        const struct pin_context_row *r=&snapshot.rows[i];
        if(r->id!=id||r->type!=PIN_CONTEXT_CHOICE||(r->flags&PIN_CONTEXT_ROW_F_DISABLED)||index>=pin_context_choice_count(r->value))continue;
        pending=(struct pin_context_event){.size=sizeof pending,.id=id,.value=index};
        queued=1;return 1;
    }
    return 0;
}
