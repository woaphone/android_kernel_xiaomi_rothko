#include "../android/binder_internal.h"
#include "rkx.h"

static bool rkx_buffers_equal(struct binder_alloc *alloc,
			      struct binder_buffer *queued, struct binder_buffer *incoming)
{
	u8 previous[64], next[64];
	size_t offset, count;

	if (queued->data_size != incoming->data_size)
		return false;
	for (offset = 0; offset < incoming->data_size; offset += count) {
		count = min(sizeof(previous), incoming->data_size - offset);
		if (binder_alloc_copy_from_buffer(alloc, previous, queued, offset, count) ||
		    binder_alloc_copy_from_buffer(alloc, next, incoming, offset, count) ||
		    memcmp(previous, next, count))
			return false;
	}
	return true;
}

struct binder_transaction *rkx_find_outdated_transaction(struct binder_transaction *txn,
							struct binder_proc *proc,
							struct list_head *pending)
{
	struct binder_buffer *incoming = txn->buffer;
	struct binder_work *work;
	u8 strategy = RKX_FREE_ASYNC_SKIP;

	if (!smp_load_acquire(&rkx_binder_queue_ready) || incoming->offsets_size ||
	    list_empty(pending) || !rkx_is_frozen(proc->tsk))
		return NULL;
	if (rkx_free_async_has_entries() && incoming->data_size > RKX_PARCEL_OFFSET) {
		u8 parcel[RKX_INTERFACETOKEN_BUFF_SIZE];
		char token[RKX_INTERFACETOKEN_BUFF_SIZE] = {};
		size_t length = round_down(min(sizeof(parcel), incoming->data_size), 4);
		size_t offset;

		if (length > RKX_PARCEL_OFFSET &&
		    !binder_alloc_copy_from_buffer(&proc->alloc, parcel, incoming, 0, length)) {
			for (offset = RKX_PARCEL_OFFSET; offset + 1 < length; offset += 2) {
				if (!parcel[offset] || parcel[offset + 1])
					break;
				token[(offset - RKX_PARCEL_OFFSET) / 2] = parcel[offset];
			}
			rkx_free_async_lookup_rcu(token, txn->code, &strategy);
		}
	}
	if (strategy == RKX_FREE_ASYNC_SKIP)
		return NULL;
	list_for_each_entry(work, pending, entry) {
		struct binder_transaction *queued;
		struct binder_buffer *buffer;

		if (work->type != BINDER_WORK_TRANSACTION)
			continue;
		queued = container_of(work, struct binder_transaction, work);
		buffer = queued->buffer;
		if (queued->code != txn->code || queued->flags != txn->flags ||
		    buffer->pid != incoming->pid || buffer->offsets_size)
			continue;
		if (strategy == RKX_FREE_ASYNC_BY_CODE ||
		    rkx_buffers_equal(&proc->alloc, buffer, incoming))
			return queued;
	}
	return NULL;
}
