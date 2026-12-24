// SPDX-License-Identifier: MIT
/* Included in the framework owner's translation unit. With five nonempty
 * disjoint masks there are at most five simultaneous activities. "current"
 * remains a read-only projection for existing foreground diagnostics. */
#ifndef XIAOTAI_LEASE_REVOKE_MS
#define XIAOTAI_LEASE_REVOKE_MS 5000U
#endif
#define ALL_RESOURCES (XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | \
                       XIAOTAI_RESOURCE_LINK | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_SCREEN)

static current_activity_t *lease_by_id(uint32_t id)
{
    if (!s_fw || !id) return NULL;
    for (size_t i = 0; i < LEASE_COUNT; ++i)
        if (s_fw->leases[i].id == id) return &s_fw->leases[i];
    return NULL;
}

static void lease_update_projection(void)
{
    current_activity_t current = {0};
    uint32_t occupied = 0;
    for (size_t i = 0; i < LEASE_COUNT; ++i) {
        const current_activity_t *entry = &s_fw->leases[i];
        if (!entry->id) continue;
        occupied |= entry->activity.resources;
        if (entry->quarantined) continue;
        if (!current.id || entry->priority > current.priority) current = *entry;
    }
    s_fw->current = current;
    atomic_store(&s_activity_active, occupied);
}

uint32_t xiaotai_activity_resources(void) { return atomic_load(&s_activity_active); }
bool xiaotai_activity_active(void) { return xiaotai_activity_resources() != 0; }
uint32_t xiaotai_activity_forced_releases(void)
{
    return s_fw && xiaotai_on_owner() ? s_fw->forced_releases : 0;
}
uint32_t xiaotai_activity_current(const char **name)
{
    if (!s_fw) return 0;
    if (name) *name = s_fw->current.id ? s_fw->current.activity.name : NULL;
    return s_fw->current.id;
}
void xiaotai_activity_set_generation(uint32_t id, uint32_t generation)
{
    if (!xiaotai_on_owner()) return;
    current_activity_t *entry = lease_by_id(id);
    if (!entry || entry->quarantined || entry->ending || entry->activity.generation == generation) return;
    entry->activity.generation = generation;
    lease_update_projection();
    attachments_notify(entry->activity.name, id, generation, NOTIFY_SESSION);
}
uint32_t xiaotai_activity_generation(uint32_t id)
{
    current_activity_t *entry = lease_by_id(id);
    return entry ? entry->activity.generation : 0;
}
/* A timeout revokes the logical activity and its generation immediately.
 * Keep only the id and mask until its worker confirms teardown with end(id).
 * No retained callback, borrowed pointer or timer. Unrelated masks stay usable. */
static void lease_finish(current_activity_t *entry, bool timeout)
{
    if (!entry || entry->ending) return;
    const uint32_t id = entry->id, resources = entry->activity.resources;
    entry->ending = true;
    if (!entry->quarantined)
        attachments_notify(entry->activity.name, id, entry->activity.generation, NOTIFY_END);
    memset(entry, 0, sizeof(*entry));
    if (timeout) {
        entry->id = id;
        entry->activity.resources = resources;
        entry->quarantined = true;
    }
    lease_update_projection();
    announce(s_fw->current.id ? s_fw->current.activity.name : NULL);
}

void xiaotai_activity_end(uint32_t id)
{
    if (xiaotai_on_owner()) lease_finish(lease_by_id(id), false);
}

/* Snapshot the ids before calling out. A callback may release several
 * resources synchronously, or enqueue an asynchronous shutdown. */
static void lease_request_cleanup(uint32_t resources, xiaotai_revoke_t reason)
{
    uint32_t revoke[LEASE_COUNT];
    size_t count = 0;
    const int64_t deadline = xiaotai_time_us() + (int64_t)XIAOTAI_LEASE_REVOKE_MS * 1000;
    for (size_t i = 0; i < LEASE_COUNT; ++i) {
        current_activity_t *entry = &s_fw->leases[i];
        if (entry->id && !entry->quarantined && (entry->activity.resources & resources) &&
            !entry->release_by && !entry->ending) {
            entry->release_by = deadline;
            revoke[count++] = entry->id;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        current_activity_t *entry = lease_by_id(revoke[i]);
        if (!entry) continue;
        if (!entry->activity.revoked) {
            xiaotai_activity_end(entry->id);
            continue;
        }
        const int16_t previous = fw_app_enter(entry->app);
        entry->activity.revoked(entry->id, reason, entry->activity.ctx);
        fw_app_leave(previous);
    }
}

static void lease_expire(int64_t now)
{
    for (size_t i = 0; i < LEASE_COUNT; ++i) {
        current_activity_t *entry = &s_fw->leases[i];
        if (!entry->id || !entry->release_by || entry->release_by > now) continue;
        ++s_fw->forced_releases;
        XIAOTAI_LOGW(TAG, "lease timeout id=%lu mask=%lu", (unsigned long)entry->id,
                     (unsigned long)entry->activity.resources);
        lease_finish(entry, true);
    }
}

xiaotai_err_t xiaotai_activity_resize(uint32_t id, uint32_t resources)
{
    if (!id || !resources || (resources & ~ALL_RESOURCES)) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    current_activity_t *entry = lease_by_id(id);
    if (!entry || entry->release_by || entry->ending || entry->quarantined) return XIAOTAI_ERR_INVALID_STATE;
    if ((xiaotai_activity_resources() & ~entry->activity.resources) & resources) return XIAOTAI_ERR_BUSY;
    entry->activity.resources = resources;
    lease_update_projection();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_activity_begin(const xiaotai_activity_t *activity, uint32_t *id)
{
    if (!activity || !activity->name || !id || !activity->resources ||
        (activity->resources & ~ALL_RESOURCES)) return XIAOTAI_ERR_INVALID_ARG;
    if (!s_fw || !xiaotai_on_owner()) return XIAOTAI_ERR_INVALID_STATE;
    if (s_fw->quiesce_ticket || atomic_load(&s_restart_pending)) return XIAOTAI_ERR_BUSY;
    const uint8_t priority = priority_of(activity->name);
    current_activity_t *slot = NULL;
    bool conflict = false;
    for (size_t i = 0; i < LEASE_COUNT; ++i) {
        current_activity_t *other = &s_fw->leases[i];
        if (!other->id) { if (!slot) slot = other; continue; }
        if (!(other->activity.resources & activity->resources)) continue;
        if (other->quarantined || other->ending || !preempts(activity->name, priority, other)) return XIAOTAI_ERR_BUSY;
        conflict = true;
    }
    if (conflict) {
        lease_request_cleanup(activity->resources, XIAOTAI_REVOKE_PREEMPTED);
        return XIAOTAI_ERR_BUSY;
    }
    if (!slot) return XIAOTAI_ERR_BUSY;
    do { ++s_fw->next_activity_id; } while (!s_fw->next_activity_id || lease_by_id(s_fw->next_activity_id));
    *slot = (current_activity_t){.id = s_fw->next_activity_id, .activity = *activity, .priority = priority,
                                 .app = s_fw->running_app};
    *id = slot->id;
    lease_update_projection();
    attachments_notify(activity->name, *id, activity->generation, NOTIFY_BEGIN);
    announce(s_fw->current.id ? s_fw->current.activity.name : NULL);
    return XIAOTAI_OK;
}
