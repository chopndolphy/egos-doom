#include "egos.h"
#include "process.h"
#include <string.h>
#include "queue.h"

#define USER_PID_START 5
#define PRIORITY_LEVELS 3

static queue_t priority_queues[PRIORITY_LEVELS]; // highest-priority is index 0
static queue_t sleep_queue;

int get_priority(int pid) {
    ASSERT(PRIORITY_LEVELS == 3, "get_priority: implementation assumes 3 priority levels");
    if (pid < USER_PID_START) {
        return 0;
    }
    
    struct process *p = &proc_set[pid2idx(pid)];
    float cpu_quanta = (float)p->schd_attr.longlongs[4] / QUANTUM; // cpu_time
    
    if (cpu_quanta <= 1.0) {
        return 0;
    } else if (cpu_quanta <= 2.0) {
        return 1;
    } else {
        return 2;
    }
}

/* [lab3-ex3]
 * initialize MLFQ data structures */
static void mlfq_init() {
    for (int i = 0; i < PRIORITY_LEVELS; i++) {
        queue_init(&priority_queues[i]);
    }
    queue_init(&sleep_queue);
}


/* [lab3-ex3]
 * Implement the MLFQ scheduler.
 *
 * Requirements:
 *   - Return the pid of the next runnable process.
 *   - If no other process is runnable and the current process is in
 *     PROC_RUNNING, allow the current process to continue running.
 *   - If no process is runnable, return 0.
 *   - Always place system processes (pid < USER_PID_START) in the
 *     highest-priority queue.
 *   - Do not enqueue processes of state PROC_UNUSED.
 *
 * Hints:
 *   - Check the process state before selecting it to run; a dequeued
 *     process may no longer be runnable (e.g., it may be waiting).
 *   - Maintain the following invariants for a robust MLFQ implementation:
 *       -- The currently running process is not present in any queue.
 *       -- All processes except the currently running one appear in exactly one queue.
 *       -- No pid appears in more than one queue.
 *   - Use pid2idx() and idx2pid() to translate between PID and index in
 *     `proc_set` for code robustness.
 */
int mlfq() {
    while (1) {
        // handle sleep queue
        node_t *sleep_curr = sleep_queue.head;
        while (sleep_curr) {
            node_t *next = sleep_curr->next;
            int pid = (int)(long)sleep_curr->item;
            struct process *process = &proc_set[pid2idx(pid)];
            ulonglong now = earth->gettime();
            ulonglong wake_time = process->schd_attr.longlongs[5] + process->schd_attr.ints[14] * QUANTUM;
            
            if (now >= wake_time) {
                proc_set_runnable(pid);
                rm_item(&sleep_queue, (void*)(long)pid);
            }
            sleep_curr = next;
        }

        // loop through proc_set and enqueue ready or runnable processes not already queued (except the current one)
        for (int i = 1; i <= MAX_NPROCESS; i++) {
            if (i == curr_proc_idx) {
                continue;
            }
            
            struct process* p = &proc_set[i];
            if (p->status == PROC_RUNNABLE || p->status == PROC_READY) {
                int found = 0;
                for (int q = 0; q < PRIORITY_LEVELS; q++) {
                    if (in_queue(&priority_queues[q], (void*)(long)p->pid)) {
                        found = 1;
                        break;
                    }
                }
                
                if (!found) {
                    enqueue(&priority_queues[get_priority(p->pid)], (void*)(long)p->pid);
                }
            }
        }

        // dequeue the queues in order of priority level
        for (int i = 0; i < PRIORITY_LEVELS; i++) {
            while (priority_queues[i].head) {
                int pid = (int)(long)dequeue(&priority_queues[i]);
                
                enum proc_status status = proc_set[pid2idx(pid)].status;

                if (status == PROC_READY || status == PROC_RUNNABLE) {
                    // put the current process on the queue now that we have chosen a new process
                    if (curr_status == PROC_RUNNABLE || curr_status == PROC_RUNNING) {
                        enqueue(&priority_queues[get_priority(curr_pid)], (void*)(long)curr_pid);
                    }
                    return pid2idx(pid);
                }
            }
        }
        
        // if theres nothing else to run, keep running the current process
        if (curr_status == PROC_RUNNING || curr_status == PROC_RUNNABLE) {
            return curr_proc_idx;
        }
        
        if (!sleep_queue.head) {
        for (int i = 1; i <= 10; i++) {
            struct process *p = &proc_set[i];
            uint pid = idx2pid(i);
            uint status = p->status;
            uint syscall_type = p->syscall.type;
            uint syscall_status = p->syscall.status;
            
            printf("pid: %d. status: %d. syscall_type: %d. syscall_status = %d\n", pid, status, syscall_type, syscall_status);
        }
            return MAX_NPROCESS;
        }
    }
}


/* [lab3-ex3]
 * TODO: Update the MLFQ-related information for pid. */
void mlfq_update(int pid, enum state_transition tran, int time_units) {
    // initalize MLFQ; first called by proc_sys before schedule()
    static int initialized = 0;
    if (!initialized) {
        mlfq_init();
        initialized++;
    }

    switch (tran) {
        case PROC_ON_ARRIVE:
            break;
        case PROC_ON_SCHED_IN:
            break;
        case PROC_ON_SCHED_OUT:
            break;
        case PROC_ON_STOP: {
            int removed = 0;
            for (int i = 0; i < PRIORITY_LEVELS; i++) {
                removed += try_rm_item(&priority_queues[i], (void*)(long)pid);
            }
            // 0 if the process stops while running, 1 if it stops while queued
            ASSERT(removed <= 1, "mlfq_update: pid removed from multiple queues on stop");
            break;
        }
        case PROC_ON_SLEEP: {
            int removed = 0;
            for (int i = 0; i < PRIORITY_LEVELS; i++) {
                removed += try_rm_item(&priority_queues[i], (void*)(long)pid);
            }
            // 0 if the process stops while running, 1 if it stops while queued
            ASSERT(removed <= 1, "mlfq_update: pid removed from multiple queues on stop");

            enqueue(&sleep_queue, (void*)(long)pid); 
            break;
        }
    }
}
