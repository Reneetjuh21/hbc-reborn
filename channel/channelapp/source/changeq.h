#ifndef HBC_CHANGEQ_H
#define HBC_CHANGEQ_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

// The app folders file requests changed, oldest first and each once, until
// the menu reloads them (devnet.c). It has no limit: an upload of many apps
// used to lose all but 8. The caller allocates and frees the nodes, and keeps
// the two threads apart.
typedef struct changeq_node {
	struct changeq_node *next;
	char name[64];
} changeq_node;

typedef struct {
	changeq_node *first, *last;
} changeq;

// False when the folder is in it already (FAT ignores case): n is not kept.
static inline bool changeq_add(changeq *q, changeq_node *n) {
	changeq_node *i;

	for (i = q->first; i; i = i->next)
		if (!strcasecmp(i->name, n->name))
			return false;
	n->next = NULL;
	if (q->last)
		q->last->next = n;
	else
		q->first = n;
	q->last = n;
	return true;
}

// The oldest, now the caller's, or NULL.
static inline changeq_node *changeq_take(changeq *q) {
	changeq_node *n = q->first;

	if (n) {
		q->first = n->next;
		if (!q->first)
			q->last = NULL;
	}
	return n;
}

#endif
