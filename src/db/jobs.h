#ifndef BARE_JOBS_INTERNAL_H
#define BARE_JOBS_INTERNAL_H
#include "bare_jobs.h"
bool bare_job_input_valid(const bare_job_input *);
bare_status bare_job_enqueue_scheduled(bare_tx *, const bare_job_input *, bare_str schedule);
#endif
