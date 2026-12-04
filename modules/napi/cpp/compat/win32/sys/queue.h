/*
 * The BSD <sys/queue.h> list macros the Node-API layer uses, for Windows,
 * which has no such header. Same semantics as the BSD originals.
 */
#ifndef RNQJS_COMPAT_SYS_QUEUE_H
#define RNQJS_COMPAT_SYS_QUEUE_H

#include <stddef.h>

/* Doubly linked list: O(1) removal of any element. */
#define LIST_HEAD(name, type) \
    struct name {             \
        struct type *lh_first; \
    }

#define LIST_ENTRY(type)          \
    struct {                      \
        struct type *le_next;     \
        struct type **le_prev;    \
    }

#define LIST_INIT(head) ((head)->lh_first = NULL)
#define LIST_EMPTY(head) ((head)->lh_first == NULL)
#define LIST_FIRST(head) ((head)->lh_first)
#define LIST_NEXT(elm, field) ((elm)->field.le_next)

#define LIST_INSERT_HEAD(head, elm, field)                                  \
    do {                                                                    \
        if (((elm)->field.le_next = (head)->lh_first) != NULL)              \
            (head)->lh_first->field.le_prev = &(elm)->field.le_next;        \
        (head)->lh_first = (elm);                                           \
        (elm)->field.le_prev = &(head)->lh_first;                           \
    } while (0)

#define LIST_REMOVE(elm, field)                                             \
    do {                                                                    \
        if ((elm)->field.le_next != NULL)                                   \
            (elm)->field.le_next->field.le_prev = (elm)->field.le_prev;     \
        *(elm)->field.le_prev = (elm)->field.le_next;                       \
    } while (0)

#define LIST_FOREACH(var, head, field) \
    for ((var) = LIST_FIRST(head); (var) != NULL; (var) = LIST_NEXT(var, field))

/* Singly linked list. */
#define SLIST_HEAD(name, type) \
    struct name {              \
        struct type *slh_first; \
    }

#define SLIST_ENTRY(type)      \
    struct {                   \
        struct type *sle_next; \
    }

#define SLIST_INIT(head) ((head)->slh_first = NULL)
#define SLIST_EMPTY(head) ((head)->slh_first == NULL)
#define SLIST_FIRST(head) ((head)->slh_first)
#define SLIST_NEXT(elm, field) ((elm)->field.sle_next)

#define SLIST_INSERT_HEAD(head, elm, field)          \
    do {                                             \
        (elm)->field.sle_next = (head)->slh_first;   \
        (head)->slh_first = (elm);                   \
    } while (0)

#define SLIST_REMOVE_HEAD(head, field) \
    ((head)->slh_first = (head)->slh_first->field.sle_next)

#define SLIST_REMOVE(head, elm, type, field)                          \
    do {                                                             \
        if ((head)->slh_first == (elm)) {                            \
            SLIST_REMOVE_HEAD(head, field);                          \
        } else {                                                     \
            struct type *curelm = (head)->slh_first;                 \
            while (curelm->field.sle_next != (elm))                  \
                curelm = curelm->field.sle_next;                     \
            curelm->field.sle_next = curelm->field.sle_next->field.sle_next; \
        }                                                            \
    } while (0)

#define SLIST_FOREACH(var, head, field) \
    for ((var) = SLIST_FIRST(head); (var) != NULL; (var) = SLIST_NEXT(var, field))

#endif
