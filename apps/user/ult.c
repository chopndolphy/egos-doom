/*
 * (C) 2023, Cornell University
 * All rights reserved.
 */

/* Author: Robbert van Renesse
 * Description: queue and user-level threading
 * Students implement a queue and a threading package;
 * And then spawn multiple threads as either producer or consumer.
 *
 * Updated by CS6640 23fall and 26spring staff
 */

#include "app.h"
#include "queue.h"

/** These two functions are defined in app/user/thread.s **/
void ctx_start(void** old_sp, void* new_sp);
void ctx_switch(void** old_sp, void* new_sp);

/** Multi-threading functions **/
void thread_create(void (*f)(void *), void *arg, unsigned int stack_size);
void thread_yield();
void thread_exit();

enum THREAD_STATUS {
    THREAD_READY,
    THREAD_RUNNING,
    THREAD_TERMINATED,
};

typedef struct thread_t {
    uint thread_id;
    uchar status;
    void (*entry_func)(void *); 
    void *entry_arg;
    void *sp;
    void *pc;
    void *registers;
    void *stack_base;
} thread_t;

static uint next_thread_id = 0;
static thread_t *current_thread = NULL;
static queue_t  *thread_queue   = NULL;
static thread_t *zombie_thread  = NULL;

static void cleanup_zombie() {
    if (zombie_thread) {
        if (zombie_thread->stack_base) { // NULL check, to handle the case of the main thread
            free(zombie_thread->stack_base);
        }
        free(zombie_thread);
        zombie_thread = NULL;
    }
}

void thread_init(){
    current_thread = (thread_t *)malloc(sizeof(thread_t));
    current_thread->thread_id = next_thread_id++;
    current_thread->status = THREAD_RUNNING;
    current_thread->stack_base = NULL;
    
    thread_queue = (queue_t *)malloc(sizeof(queue_t));
    queue_init(thread_queue);
}


void thread_create(void (*f)(void *), void *arg, unsigned int stack_size) {
    thread_t *new_thread = (thread_t *)malloc(sizeof(thread_t));
    new_thread->thread_id = next_thread_id++;
    new_thread->status = THREAD_READY;
    new_thread->entry_func = f;
    new_thread->entry_arg = arg;
    new_thread->stack_base = malloc(stack_size);
    new_thread->sp = new_thread->stack_base + stack_size;

    thread_t *old_thread = current_thread;
    old_thread->status = THREAD_READY;
    enqueue(thread_queue, old_thread);

    current_thread = new_thread;
    ctx_start(&old_thread->sp, new_thread->sp);
}



void ctx_entry(void){
    current_thread->status = THREAD_RUNNING;
    current_thread->entry_func(current_thread->entry_arg);
    thread_exit();
}


void thread_yield(){
    cleanup_zombie();

    thread_t *next = (thread_t *)dequeue(thread_queue);

    if (!next) { // no more threads
        return;
    }

    thread_t *old = current_thread;
    old->status = THREAD_READY;
    enqueue(thread_queue, old);

    next->status = THREAD_RUNNING;
    current_thread = next;

    ctx_switch(&old->sp, current_thread->sp);
}

void thread_exit(){
    cleanup_zombie();

    thread_t *next = (thread_t *)dequeue(thread_queue);

    if (!next) { // exiting from the last thread
        exit(0);
    }

    current_thread->status = THREAD_TERMINATED;
    zombie_thread = current_thread;

    next->status = THREAD_RUNNING;
    current_thread = next;

    ctx_switch(&zombie_thread->sp, current_thread->sp);
}

/* ===========================
 * test cases from ult_test.c
 * ===========================
 * */
void test_create();
void test_stack();
void test_exit();
void test_single_yield();
void test_pingpong_yield();
void test_producer_consumer();


int main(int argc, char **argv) {

    if (argc != 2) {
        printf("Usage: ult <test: a-f>\n");
        exit(1);
    }

    switch ((argv)[1][0]) {
        /* test cases for [lab2-ex4]
         * These tests touch thread_init, thread_create, and ctx_entry.
         * You should run one test at a time.
         */
        case 'a':
            test_create();
            break;
        case 'b':
            test_stack();
            break;
        /* test case for [lab2-ex5]
         * These tests touch all functions.
         * You should run one test at a time.
         */
        case 'c':
            test_exit();
            break;
        case 'd':
            test_single_yield();
            break;
        case 'e':
            test_pingpong_yield();
            break;
        case 'f':
            test_producer_consumer();
            break;
        default:
            printf("test-%s is unknown. Choose from test-[a..f]\n", argv[1]);
    }

    return 0;
}

