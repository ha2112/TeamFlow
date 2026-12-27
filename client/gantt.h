// Client task cache and ASCII Gantt renderer (design slides 7, 12, 23, 25, 38).
#ifndef TF_GANTT_H
#define TF_GANTT_H

#include "cJSON.h"

// Updates the task cache from any RES or EVENT data object (merges only newer versions).
// When is_snapshot is 1 (GET_TASKS RES), replaces the cached task set for data.project_id.
// Returns 1 if the currently active Gantt project was affected and should be re-rendered.
int gantt_update_from_json(const cJSON *data, int is_snapshot);

// Returns the newest known version of task_id, or 0 if unknown.
long long gantt_known_version(long long task_id);

// Sets the active project whose ASCII Gantt refreshes automatically on TASK_* updates (0 = off).
void gantt_set_active(long long project_id);
long long gantt_active_project(void);

// Renders the ASCII Gantt chart for project_id from the client's task cache.
void gantt_render(long long project_id);

#endif
