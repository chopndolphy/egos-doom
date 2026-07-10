#pragma once

#include "egos.h"
#include "malloc.h"

/* Note:
 * you should test your code thoroughly.
 * It will be extremely difficult to debug your user-level threading,
 * if there is a bug in your queue implementation.
 */

typedef struct node_t {
    struct node_t *next;
    void *item;
} node_t;


typedef struct queue_t {
    struct node_t *head;
    struct node_t *tail;
} queue_t;


/* initialize queue head and tail */
void queue_init(queue_t *q) {
    ASSERT(q != NULL, "queue_init: queue pointer is NULL");

    q->head = NULL;
    q->tail = NULL;
}

/* add the "item" to the tail of the queue "q".
 * note: you should wrap the "item" in a "node_t"*/
void enqueue(queue_t *q, void *item) {
    ASSERT(q != NULL, "enqueue: queue pointer is NULL");
    ASSERT((q->head == NULL) == (q->tail == NULL), "enqueue: queue invariant violated");

    node_t *node = (node_t *)malloc(sizeof(node_t)); 
    ASSERT(node != NULL, "enqueue: malloc failed");

    node->item = item;
    node->next = NULL;

    if (!q->head) { // empty queue
        q->head = node;
        q->tail = node;

    } else {
        ASSERT(q->tail->next == NULL, "enqueue: tail->next should be NULL");
        q->tail->next = node;
        q->tail = node;
    }
}

/* remove and return the item at the front of the queue "q".
 * note: you should free memory allocated by enqueue.
 */
void *dequeue(queue_t *q) {
    ASSERT(q != NULL, "dequeue: queue pointer is NULL");
    ASSERT((q->head == NULL) == (q->tail == NULL), "dequeue: queue invariant violated");

    if (!q->head) { // empty queue
        return NULL;
    }

    node_t *node = q->head;

    if (q->head == q->tail) { // one node left
        q->head = NULL;
        q->tail = NULL;
    } else {
        q->head = node->next;
    }

    void *item = node->item;
    free(node);

    return item;
}

/* [lab3-ex3]
 * the following functions can be useful for your MLFQ.
 */

// check if the "target" is in the queue "q"
int in_queue(queue_t *q, void *target) {
    ASSERT(q != NULL, "in_queue: queue pointer is NULL");

    if (!q->head) { // empty queue
        return 0;
    }

    node_t *curr = q->head;

    if (curr->item == target) { // first node
        return 1;
    }

    while (curr->next) {
        curr = curr->next;

        if (curr->item == target) {
            return 1;
        }
    }

    return 0;
}

// try to remove the "target" from the queue "q",
// but the target may or may not in the queue.
int try_rm_item(queue_t *q, void *target) {
    ASSERT(q != NULL, "try_rm_item: queue pointer is NULL");

    if (!q->head) {
        return 0;
    }

    node_t *curr = q->head;

    if (curr->item == target) {
        dequeue(q);
        return 1;
    }

    while (curr->next) {
        if (curr->next->item == target) {
            node_t *node = curr->next;
            curr->next = node->next;
            if (node == q->tail) {
                q->tail = curr;
            }
            free(node);
            return 1;
        }
        curr = curr->next;
    }

    return 0;
}

// remove the "target" from the queue "q",
// the target must be in the queue; otherwise, there is an error
void rm_item(queue_t *q, void *target) {
    ASSERT(q != NULL, "rm_item: queue pointer is NULL");
    int removed = try_rm_item(q, target);
    ASSERT(removed != 0, "rm_item: item not found in queue");
}

// print the queue with whatever information you think is useful
void dump_queue(queue_t *q) {
    ASSERT(q != NULL, "dump_queue: queue pointer is NULL");

    int item_count = 0;
    printf("printing q at address %p\n", q);
    node_t *node = q->head;
    while (node) {
        printf("Node %d: item at address %p\n", item_count, node->item);
        item_count++;
        node = node->next;
    }
    printf("Total item count: %d\n", item_count);
}
