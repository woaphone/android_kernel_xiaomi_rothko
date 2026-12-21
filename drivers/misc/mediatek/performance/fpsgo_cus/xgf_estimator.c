// SPDX-License-Identifier: GPL-2.0
/* Native XGF frame estimator for the 6.18 scheduler. */
#include <linux/hardirq.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/mutex.h>
#include <linux/percpu.h>
#include <linux/sched.h>
#include <linux/sched/clock.h>
#include <linux/seqlock.h>
#include <linux/smp.h>
#include <linux/sort.h>
#include <trace/events/irq.h>
#include <trace/events/sched.h>
#include <trace/events/timer.h>

#include "xgf_estimator.h"

#define XGF_SLOTS 2048
#define XGF_BATCH 8
#define XGF_MAX_TASKS 100
#define XGF_MAX_EDGES 1024
#define XGF_STREAMS 64
/* Stock fpsgo_comp2xgf_do_recycle keeps render state for 1s. */
#define XGF_STREAM_GAP_NS (NSEC_PER_SEC)
#define XGF_DEP_FRAMES_MIN 2
#define XGF_DEP_FRAMES_MAX 20
/* Look back slightly before the frame for a block that started earlier. */
#define XGF_DEP_LOOKBACK_NS (10ULL * NSEC_PER_MSEC)
#define XGF_MAX_HOPS 8
#define XGF_ROOT_PAIRS 32

/* Event buffer mirroring the factory IRQ/sched/HRTIMER event model. */
#define XGF_EVT_SLOTS 1024
#define XGF_EVT_BATCH 16

/* Factory EMA2 model: 8-tap predictor over a 200-frame training window. */
#define XGF_EMA2_TAPS 8
#define XGF_EMA2_WINDOW 200
#define XGF_EMA2_SCALE 65536LL
#define XGF_EMA2_MAX_K 62259LL /* 0.95 in Q16, keeps the AR filter stable */
#define XGF_EMA2_MAX_US (1ULL << 20)
#define XGF_EMA2_MAX_COEF (8LL * XGF_EMA2_SCALE)

/* Factory enum XGF_EVENT values, aligned with xgf.h. */
enum xgf_event_type {
	XGF_EVT_IRQ_ENTRY = 0,
	XGF_EVT_IRQ_EXIT = 1,
	XGF_EVT_SCHED_WAKING = 2,
	XGF_EVT_SCHED_SWITCH = 3,
	XGF_EVT_HRTIMER_ENTRY = 4,
	XGF_EVT_HRTIMER_EXIT = 5,
};

/* For a switch, peer is zero (runnable) or -1 (blocked). A positive peer
 * describes a waking edge from tid to peer during the current CPU slice.
 */
struct xgf_sample {
	u64 begin, end, exec;
	int tid, peer;
};

struct xgf_event {
	u64 ts, addr;
	int type, cpu, pid, peer, state;
};

struct xgf_ring {
	seqcount_t seq;
	u64 head, since, exec_base;
	bool exec_valid;
	int running;
	struct xgf_sample samples[XGF_SLOTS];
};

struct xgf_evt_ring {
	seqcount_t seq;
	u64 head;
	unsigned int irq_nest;
	unsigned int hrtimer_nest;
	struct xgf_event events[XGF_EVT_SLOTS];
};

static DEFINE_PER_CPU(struct xgf_ring, rings);
static DEFINE_PER_CPU(struct xgf_evt_ring, evt_rings);
static DEFINE_MUTEX(capture_lock);
static u64 capture_start;

static void append_sample(struct xgf_ring *r, int tid, int peer, u64 ts, u64 exec)
{
	struct xgf_sample *s = &r->samples[r->head++ % XGF_SLOTS];

	s->begin = r->since;
	s->end = ts;
	s->exec = exec;
	s->tid = tid;
	s->peer = peer;
}

static void append_event(struct xgf_evt_ring *r, int type, u64 ts,
			 int pid, int peer, int state, u64 addr)
{
	struct xgf_event *e = &r->events[r->head++ % XGF_EVT_SLOTS];

	e->ts = ts;
	e->type = type;
	e->cpu = raw_smp_processor_id();
	e->pid = pid;
	e->peer = peer;
	e->state = state;
	e->addr = addr;
}

static void on_switch(void *data, bool preempt, struct task_struct *prev,
		      struct task_struct *next, unsigned int prev_state)
{
	struct xgf_ring *r;
	struct xgf_evt_ring *er;
	unsigned long flags;
	u64 ts, exec = U64_MAX;
	int peer;

	local_irq_save(flags);
	ts = local_clock();
	r = this_cpu_ptr(&rings);
	er = this_cpu_ptr(&evt_rings);

	write_seqcount_begin(&er->seq);
	append_event(er, XGF_EVT_SCHED_SWITCH, ts, next->pid, prev->pid,
		     (!preempt && prev_state) ? 1 : 0, 0);
	write_seqcount_end(&er->seq);

	write_seqcount_begin(&r->seq);
	/* The outgoing task has been accounted under its rq lock. */
	if (r->exec_valid && r->running == prev->pid)
		exec = prev->se.sum_exec_runtime - r->exec_base;
	peer = !preempt && prev_state ? -1 : 0;
	append_sample(r, prev->pid, peer, ts, exec);
	r->exec_base = next->se.sum_exec_runtime;
	r->exec_valid = true;
	r->since = ts;
	r->running = next->pid;
	write_seqcount_end(&r->seq);
	local_irq_restore(flags);
}

static void on_waking(void *data, struct task_struct *p)
{
	struct xgf_ring *r;
	struct xgf_evt_ring *er;
	unsigned long flags;
	u64 ts;
	unsigned int nest;
	bool irq_ctx;

	if (!p)
		return;
	local_irq_save(flags);
	ts = local_clock();
	er = this_cpu_ptr(&evt_rings);
	/* Context recorded by IRQ/HRTIMER entry/exit event pairs. */
	nest = (er->irq_nest ? 1U : 0U) | (er->hrtimer_nest ? 2U : 0U);
	irq_ctx = !in_task() || nest != 0;
	write_seqcount_begin(&er->seq);
	append_event(er, XGF_EVT_SCHED_WAKING, ts, p->pid, current->pid,
		     (irq_ctx ? 1 : 0) | ((int)nest << 1), 0);
	write_seqcount_end(&er->seq);
	/*
	 * An interrupt/timer wake is not a dependency on the interrupted
	 * task. Keep the event for IRQ context analysis but do not charge
	 * the interrupted task's CPU slice as the waker.
	 */
	if (irq_ctx || current == p) {
		local_irq_restore(flags);
		return;
	}
	r = this_cpu_ptr(&rings);
	write_seqcount_begin(&r->seq);
	append_sample(r, current->pid, p->pid, ts, U64_MAX);
	write_seqcount_end(&r->seq);
	local_irq_restore(flags);
}

static void on_irq_entry(void *data, int irq, struct irqaction *action)
{
	struct xgf_evt_ring *er;
	unsigned long flags;
	u64 ts;

	if (in_nmi())
		return;
	local_irq_save(flags);
	ts = local_clock();
	er = this_cpu_ptr(&evt_rings);
	write_seqcount_begin(&er->seq);
	if (er->irq_nest < UINT_MAX)
		er->irq_nest++;
	append_event(er, XGF_EVT_IRQ_ENTRY, ts, 0, current->pid,
		     (int)er->irq_nest, (u64)irq);
	write_seqcount_end(&er->seq);
	local_irq_restore(flags);
}

static void on_irq_exit(void *data, int irq, struct irqaction *action, int ret)
{
	struct xgf_evt_ring *er;
	unsigned long flags;
	u64 ts;

	if (in_nmi())
		return;
	local_irq_save(flags);
	ts = local_clock();
	er = this_cpu_ptr(&evt_rings);
	write_seqcount_begin(&er->seq);
	if (er->irq_nest)
		er->irq_nest--;
	append_event(er, XGF_EVT_IRQ_EXIT, ts, 0, current->pid,
		     (int)er->irq_nest, (u64)irq);
	write_seqcount_end(&er->seq);
	local_irq_restore(flags);
}

static void on_hrtimer_entry(void *data, struct hrtimer *hrtimer, ktime_t *now)
{
	struct xgf_evt_ring *er;
	unsigned long flags;
	u64 ts;

	if (in_nmi() || !hrtimer)
		return;
	local_irq_save(flags);
	ts = local_clock();
	er = this_cpu_ptr(&evt_rings);
	write_seqcount_begin(&er->seq);
	if (er->hrtimer_nest < UINT_MAX)
		er->hrtimer_nest++;
	append_event(er, XGF_EVT_HRTIMER_ENTRY, ts, 0, current->pid,
		     (int)er->hrtimer_nest, (u64)hrtimer);
	write_seqcount_end(&er->seq);
	local_irq_restore(flags);
}

static void on_hrtimer_exit(void *data, struct hrtimer *hrtimer)
{
	struct xgf_evt_ring *er;
	unsigned long flags;
	u64 ts;

	if (in_nmi() || !hrtimer)
		return;
	local_irq_save(flags);
	ts = local_clock();
	er = this_cpu_ptr(&evt_rings);
	write_seqcount_begin(&er->seq);
	if (er->hrtimer_nest)
		er->hrtimer_nest--;
	append_event(er, XGF_EVT_HRTIMER_EXIT, ts, 0, current->pid,
		     (int)er->hrtimer_nest, (u64)hrtimer);
	write_seqcount_end(&er->seq);
	local_irq_restore(flags);
}

/* Also cover a render task already on CPU which never switches in a frame. */
static void seed_cpu(void *unused)
{
	struct xgf_ring *r = this_cpu_ptr(&rings);
	struct xgf_evt_ring *er = this_cpu_ptr(&evt_rings);
	unsigned long flags;

	local_irq_save(flags);
	if (!r->since) {
		write_seqcount_begin(&r->seq);
		r->since = local_clock();
		r->running = current->pid;
		r->exec_base = current->se.sum_exec_runtime;
		r->exec_valid = true;
		write_seqcount_end(&r->seq);
	}
	er->irq_nest = 0;
	er->hrtimer_nest = 0;
	local_irq_restore(flags);
}

static int xgf_capture_register(void)
{
	int ret;

	ret = register_trace_sched_switch(on_switch, NULL);
	if (ret)
		goto out;
	ret = register_trace_sched_waking(on_waking, NULL);
	if (ret)
		goto fail_switch;
	ret = register_trace_irq_handler_entry(on_irq_entry, NULL);
	if (ret)
		goto fail_waking;
	ret = register_trace_irq_handler_exit(on_irq_exit, NULL);
	if (ret)
		goto fail_irq_entry;
	ret = register_trace_hrtimer_expire_entry(on_hrtimer_entry, NULL);
	if (ret)
		goto fail_irq_exit;
	ret = register_trace_hrtimer_expire_exit(on_hrtimer_exit, NULL);
	if (ret)
		goto fail_hrtimer_entry;
	return 0;

fail_hrtimer_entry:
	unregister_trace_hrtimer_expire_entry(on_hrtimer_entry, NULL);
fail_irq_exit:
	unregister_trace_irq_handler_exit(on_irq_exit, NULL);
fail_irq_entry:
	unregister_trace_irq_handler_entry(on_irq_entry, NULL);
fail_waking:
	unregister_trace_sched_waking(on_waking, NULL);
fail_switch:
	unregister_trace_sched_switch(on_switch, NULL);
out:
	tracepoint_synchronize_unregister();
	return ret;
}

static void xgf_capture_unregister(void)
{
	unregister_trace_sched_waking(on_waking, NULL);
	unregister_trace_sched_switch(on_switch, NULL);
	unregister_trace_irq_handler_entry(on_irq_entry, NULL);
	unregister_trace_irq_handler_exit(on_irq_exit, NULL);
	unregister_trace_hrtimer_expire_entry(on_hrtimer_entry, NULL);
	unregister_trace_hrtimer_expire_exit(on_hrtimer_exit, NULL);
	tracepoint_synchronize_unregister();
}

static u64 xgf_sat_add(u64 a, u64 b)
{
	return a > U64_MAX - b ? U64_MAX : a + b;
}

struct xgf_ema2 {
	u64 ring[XGF_EMA2_TAPS];
	u64 ac[XGF_EMA2_TAPS + 1];
	unsigned int ring_idx;
	unsigned int ring_fill;
	unsigned int train_count;
	s64 coef[XGF_EMA2_TAPS];
	s64 rho[XGF_EMA2_TAPS];
	s64 L[XGF_EMA2_TAPS];
	u64 mse_ema1;
	u64 mse_ema2;
	u64 pred_ns;
	bool trained;
};

/*
 * Levinson-Durbin solver for the 8-tap AR model. Autocorrelation samples are
 * accumulated in microseconds (matching factory state[576] * 1000 output).
 */
static void xgf_ema2_train(struct xgf_ema2 *m)
{
	s64 a[XGF_EMA2_TAPS + 1];
	s64 olda[XGF_EMA2_TAPS + 1];
	s64 rn[XGF_EMA2_TAPS + 1];
	s64 e;
	u64 r0 = m->ac[0];
	unsigned int i, j, order;
	int shift = 0;

	if (!r0 || m->train_count < XGF_EMA2_TAPS)
		return;

	while (shift < 48 && (r0 >> shift) > (1ULL << 20))
		shift++;
	for (i = 0; i <= XGF_EMA2_TAPS; i++)
		rn[i] = (s64)(m->ac[i] >> shift);
	if (rn[0] <= 0)
		return;

	for (i = 0; i <= XGF_EMA2_TAPS; i++)
		a[i] = 0;
	a[0] = XGF_EMA2_SCALE;
	e = rn[0];

	for (order = 1; order <= XGF_EMA2_TAPS; order++) {
		s64 acc = rn[order];
		s64 k, k2, factor;

		for (j = 1; j < order; j++) {
			s64 term = (a[j] * rn[order - j]) >> 16;

			acc -= term;
		}
		if (e <= 0)
			break;
		k = (acc * XGF_EMA2_SCALE) / e;
		if (k > XGF_EMA2_MAX_K)
			k = XGF_EMA2_MAX_K;
		if (k < -XGF_EMA2_MAX_K)
			k = -XGF_EMA2_MAX_K;
		m->rho[order - 1] = k;

		for (j = 1; j <= order; j++)
			olda[j] = a[j];
		for (j = 1; j < order; j++) {
			s64 v = olda[j] - ((k * olda[order - j]) >> 16);

			if (v > XGF_EMA2_MAX_COEF)
				v = XGF_EMA2_MAX_COEF;
			if (v < -XGF_EMA2_MAX_COEF)
				v = -XGF_EMA2_MAX_COEF;
			a[j] = v;
		}
		a[order] = k;

		k2 = (k * k) >> 16;
		factor = XGF_EMA2_SCALE - k2;
		if (factor < 0)
			factor = 0;
		e = (e * factor) >> 16;
		m->L[order - 1] = e;
	}

	for (i = 0; i < XGF_EMA2_TAPS; i++)
		m->coef[i] = a[i + 1];
	for (i = 0; i <= XGF_EMA2_TAPS; i++)
		m->ac[i] = 0;
	m->train_count = 0;
	m->trained = true;
}

static u64 xgf_ema2_predict(struct xgf_ema2 *m, u64 fallback_ns)
{
	s64 pred = 0;
	unsigned int i;

	if (!m->trained || m->ring_fill < XGF_EMA2_TAPS)
		return fallback_ns;
	for (i = 0; i < XGF_EMA2_TAPS; i++) {
		u64 hist = m->ring[(m->ring_idx - 1 - i) &
				   (XGF_EMA2_TAPS - 1)];

		pred += (m->coef[i] * (s64)hist) >> 16;
	}
	if (pred <= 0)
		return fallback_ns;
	if (pred > (s64)XGF_EMA2_MAX_US)
		pred = XGF_EMA2_MAX_US;
	return (u64)pred * NSEC_PER_USEC;
}

static void xgf_ema2_update(struct xgf_ema2 *m, u64 raw_ns)
{
	u64 y = div64_u64(raw_ns, NSEC_PER_USEC);
	u64 prod;
	unsigned int k;

	if (!y)
		y = 1;
	if (y > XGF_EMA2_MAX_US)
		y = XGF_EMA2_MAX_US;

	for (k = 1; k <= XGF_EMA2_TAPS; k++) {
		if (m->ring_fill >= k) {
			prod = y * m->ring[(m->ring_idx - k) &
					   (XGF_EMA2_TAPS - 1)];
			m->ac[k] = xgf_sat_add(m->ac[k], prod);
		}
	}
	m->ac[0] = xgf_sat_add(m->ac[0], y * y);
	m->ring[m->ring_idx] = y;
	m->ring_idx = (m->ring_idx + 1) & (XGF_EMA2_TAPS - 1);
	if (m->ring_fill < XGF_EMA2_TAPS)
		m->ring_fill++;
	m->train_count++;
	if (m->train_count >= XGF_EMA2_WINDOW)
		xgf_ema2_train(m);
}

static void xgf_ema2_mse(struct xgf_ema2 *m, u64 raw_ns, u64 ema1_ns,
			 u64 ema2_ns)
{
	s64 raw_us = (s64)div64_u64(raw_ns, NSEC_PER_USEC);
	s64 e1, e2;
	u64 s1, s2;

	if (raw_us > (s64)XGF_EMA2_MAX_US)
		raw_us = XGF_EMA2_MAX_US;
	e1 = raw_us - (s64)div64_u64(ema1_ns, NSEC_PER_USEC);
	e2 = raw_us - (s64)div64_u64(ema2_ns, NSEC_PER_USEC);
	e1 = clamp(e1, -(s64)XGF_EMA2_MAX_US, (s64)XGF_EMA2_MAX_US);
	e2 = clamp(e2, -(s64)XGF_EMA2_MAX_US, (s64)XGF_EMA2_MAX_US);
	s1 = (u64)(e1 * e1);
	s2 = (u64)(e2 * e2);
	m->mse_ema1 = xgf_sat_add(m->mse_ema1, s1);
	m->mse_ema2 = xgf_sat_add(m->mse_ema2, s2);
}

struct xgf_stream {
	u64 bufid, end, ema;
	u64 ema1;
	u64 ema2_ns;
	int pid, tgid, count;
	int tids[XGF_MAX_TASKS];
	u8 age[XGF_MAX_TASKS];
	u64 frames;
	unsigned int last_irq_evt;
	unsigned int last_hrtimer_evt;
	struct xgf_ema2 ema2;
};

static struct xgf_stream streams[XGF_STREAMS];

void xgf_cus_set_boost(bool enable)
{
	int cpu, ret;

	mutex_lock(&capture_lock);
	if (enable == !!capture_start)
		goto out;
	if (!enable) {
		xgf_capture_unregister();
		capture_start = 0;
		memset(streams, 0, sizeof(streams));
		goto out;
	}
	for_each_possible_cpu(cpu) {
		struct xgf_ring *r = per_cpu_ptr(&rings, cpu);
		struct xgf_evt_ring *er = per_cpu_ptr(&evt_rings, cpu);

		seqcount_init(&r->seq);
		r->since = 0;
		r->exec_valid = false;
		r->running = 0;
		r->head = 0;
		seqcount_init(&er->seq);
		er->head = 0;
		er->irq_nest = 0;
		er->hrtimer_nest = 0;
	}
	ret = xgf_capture_register();
	if (ret) {
		pr_warn_ratelimited("fpsgo: XGF capture registration failed (%d)\n",
				    ret);
		goto out;
	}
	on_each_cpu(seed_cpu, NULL, 1);
	capture_start = local_clock();
out:
	mutex_unlock(&capture_lock);
}

void xgf_cus_delete_render_info(int pid, unsigned long long bufid)
{
	int i;

	mutex_lock(&capture_lock);
	for (i = 0; i < XGF_STREAMS; i++) {
		if (streams[i].pid == pid && streams[i].bufid == bufid) {
			memset(&streams[i], 0, sizeof(streams[i]));
			break;
		}
	}
	mutex_unlock(&capture_lock);
}

struct xgf_frame {
	u64 start, end, scan_floor, ds, de, es, ee;
	int pid, edges, targets;
	u64 deq, enq;
	struct xgf_sample edge[XGF_MAX_EDGES];
	int target[XGF_MAX_TASKS]; /* Render first, then explicit SPID/MAGT. */
	u64 runtime[XGF_MAX_TASKS];
	u8 age[XGF_MAX_TASKS];
	unsigned int evt_irq, evt_hrtimer;
};

/* Protected by capture_lock; no frame allocation or large kernel stack. */
static struct xgf_frame frame;

static u64 overlap(u64 start, u64 end, u64 a, u64 b)
{
	a = max(start, a);
	b = min(end, b);
	return b > a ? b - a : 0;
}

static int add_tid(int *list, int *n, int cap, int tid)
{
	int i;

	if (tid <= 0)
		return -1;
	for (i = 0; i < *n; i++)
		if (list[i] == tid)
			return i;
	if (i == cap)
		return -1;
	list[(*n)++] = tid;
	return i;
}

/* Complete slices have exact scheduler runtime. Prorate a slice that
 * straddles a frame or queue boundary. An open slice has only residency.
 */
static u64 slice_exec(const struct xgf_sample *s, u64 duration)
{
	u64 span = s->end - s->begin;

	if (!duration || s->exec >= span)
		return duration;
	if (duration == span)
		return s->exec;
	return mul_u64_u64_div_u64(duration, s->exec, span);
}

static int account(const struct xgf_sample *s)
{
	u64 a = max(s->begin, frame.start);
	u64 b = min(s->end, frame.end);
	int i;

	/* Keep all block/wake edges in the lookback window for the
	 * multi-hop critical-path walk. Runtime is still frame-bounded.
	 */
	if (s->peer != 0 && s->end >= frame.scan_floor &&
	    s->end <= frame.end) {
		if (frame.edges == XGF_MAX_EDGES)
			return -EOVERFLOW;
		frame.edge[frame.edges++] = *s;
	}
	if (s->peer > 0 || b <= a || !s->tid)
		return 0;
	for (i = 0; i < frame.targets; i++) {
		if (s->tid != frame.target[i])
			continue;
		frame.runtime[i] += slice_exec(s, b - a);
		if (!i) {
			frame.deq += slice_exec(s, overlap(a, b, frame.ds, frame.de));
			frame.enq += slice_exec(s, overlap(a, b, frame.es, frame.ee));
		}
		break;
	}
	return 0;
}

/* Snapshot open execution and walk back to scan_floor (frame start minus
 * a short lookback). Copy small batches under seqcount; readers never
 * stall writers. A wrapped slot must not be interpreted as part of the
 * requested frame.
 */
static int scan_cpu(struct xgf_ring *r)
{
	struct xgf_sample batch[XGF_BATCH], open;
	u64 pos, head, limit, first;
	unsigned int seq;
	int i, n, ret;

	do {
		seq = read_seqcount_begin(&r->seq);
		pos = r->head;
		open = (struct xgf_sample){ .begin = r->since, .end = frame.end,
			.exec = U64_MAX, .tid = r->running };
	} while (read_seqcount_retry(&r->seq, seq));
	ret = account(&open);
	if (ret)
		return ret;
	limit = pos > XGF_SLOTS ? pos - XGF_SLOTS : 0;
	while (pos > limit) {
		n = min_t(u64, XGF_BATCH, pos - limit);
		first = pos - n;
		do {
			seq = read_seqcount_begin(&r->seq);
			head = r->head;
			for (i = 0; i < n; i++)
				batch[i] = r->samples[(pos - 1 - i) % XGF_SLOTS];
		} while (read_seqcount_retry(&r->seq, seq));
		if (head - first > XGF_SLOTS)
			return -EOVERFLOW;
		for (i = 0; i < n; i++) {
			if (batch[i].end < frame.scan_floor)
				return 0;
			ret = account(&batch[i]);
			if (ret)
				return ret;
		}
		pos = first;
	}
	return limit ? -EOVERFLOW : 0;
}

/* Count IRQ/HRTIMER events in the frame window. Writes are seqcount
 * protected so scanning never stalls tracepoint writers.
 */
static void scan_evt_cpu(struct xgf_evt_ring *r)
{
	struct xgf_event batch[XGF_EVT_BATCH];
	u64 pos, head, limit, first;
	unsigned int seq;
	int i, n;

	do {
		seq = read_seqcount_begin(&r->seq);
		pos = r->head;
	} while (read_seqcount_retry(&r->seq, seq));
	limit = pos > XGF_EVT_SLOTS ? pos - XGF_EVT_SLOTS : 0;
	while (pos > limit) {
		n = min_t(u64, XGF_EVT_BATCH, pos - limit);
		first = pos - n;
		do {
			seq = read_seqcount_begin(&r->seq);
			head = r->head;
			for (i = 0; i < n; i++)
				batch[i] =
				    r->events[(pos - 1 - i) & (XGF_EVT_SLOTS - 1)];
		} while (read_seqcount_retry(&r->seq, seq));
		if (head - pos >= XGF_EVT_SLOTS)
			break;
		for (i = 0; i < n; i++) {
			if (batch[i].ts < frame.scan_floor)
				return;
			if (batch[i].ts > frame.end)
				continue;
			if (batch[i].type == XGF_EVT_IRQ_ENTRY ||
			    batch[i].type == XGF_EVT_IRQ_EXIT)
				frame.evt_irq++;
			else if (batch[i].type == XGF_EVT_HRTIMER_ENTRY ||
				 batch[i].type == XGF_EVT_HRTIMER_EXIT)
				frame.evt_hrtimer++;
		}
		pos = first;
	}
}

static int edge_cmp(const void *a, const void *b)
{
	const struct xgf_sample *x = a, *y = b;

	if (x->end != y->end)
		return x->end < y->end ? -1 : 1;
	/* A sleep at the same timestamp precedes its wake. */
	return (x->peer > 0) - (y->peer > 0);
}

static struct xgf_stream *get_stream(int pid, int tgid, u64 bufid)
{
	struct xgf_stream *s, *oldest = &streams[0];
	int i;

	for (i = 0; i < XGF_STREAMS; i++) {
		s = &streams[i];
		if (s->pid == pid && s->tgid == tgid && s->bufid == bufid) {
			/* Explicit UX frame windows need not be contiguous. */
			if (!s->end || frame.start <= s->end ||
			    frame.start - s->end <= XGF_STREAM_GAP_NS)
				return s;
			oldest = s;
			break;
		}
		if (!s->pid || (oldest->pid && s->end < oldest->end))
			oldest = s;
	}
	*oldest = (struct xgf_stream){.pid = pid, .tgid = tgid,
				      .bufid = bufid};
	return oldest;
}

/* Keep observed dependencies sorted by age: current-frame deps get age 0,
 * previously seen deps age by one frame and expire at the horizon.
 */
static void update_history(struct xgf_stream *s, int horizon, int *dep,
			   int *n, int cap)
{
	int i, j, cur = *n;
	int level;

	if (horizon < XGF_DEP_FRAMES_MIN)
		horizon = XGF_DEP_FRAMES_MIN;
	for (i = 0; i < cur && i < XGF_MAX_TASKS; i++)
		frame.age[i] = 0;
	for (level = 1; level < horizon; level++) {
		for (i = 0; i < s->count; i++) {
			if ((int)s->age[i] + 1 != level)
				continue;
			j = add_tid(dep, n, cap, s->tids[i]);
			if (j >= cur && j < XGF_MAX_TASKS)
				frame.age[j] = (u8)level;
		}
	}
	for (i = 0; i < *n && i < XGF_MAX_TASKS; i++) {
		s->tids[i] = dep[i];
		s->age[i] = frame.age[i];
	}
	s->count = min(*n, XGF_MAX_TASKS);
}

static bool find_block(int tid, u64 deadline, u64 *block_ts)
{
	const struct xgf_sample *e;
	bool found = false;
	u64 best = 0;
	int i;

	for (i = 0; i < frame.edges; i++) {
		e = &frame.edge[i];
		if (e->peer != -1 || e->tid != tid || e->end > deadline)
			continue;
		if (!found || e->end > best) {
			best = e->end;
			found = true;
		}
	}
	if (found)
		*block_ts = best;
	return found;
}

static bool find_wake_latest(int woken, u64 after, u64 before,
			     struct xgf_sample *out)
{
	const struct xgf_sample *e, *best = NULL;
	int i;

	for (i = 0; i < frame.edges; i++) {
		e = &frame.edge[i];
		if (e->peer != woken || e->end <= after || e->end > before)
			continue;
		if (!best || e->end > best->end)
			best = e;
	}
	if (best)
		*out = *best;
	return best != NULL;
}

static u64 hop_work(const struct xgf_sample *edge, u64 block_ts,
		    bool extra_sub)
{
	u64 a = max(max(block_ts, edge->begin), frame.start);
	u64 b = min(edge->end, frame.end);
	u64 work, sub;

	if (b <= a)
		return 0;
	work = b - a;
	if (extra_sub) {
		sub = overlap(a, b, frame.ds, frame.de) +
			overlap(a, b, frame.es, frame.ee);
		if (sub > work)
			sub = work;
		work -= sub;
	}
	return work;
}

static bool path_has(const int *path, int len, int tid)
{
	int i;

	for (i = 0; i < len; i++)
		if (path[i] == tid)
			return true;
	return false;
}

/*
 * Follow wake edges backwards: render blocked -> waker -> waker's waker.
 * Inputs are one wake edge and the blocker timestamp it resolved. Returns
 * the extended path and accumulates each hop's causal CPU time.
 */
static void walk_chain(const struct xgf_sample *edge, u64 block_ts,
		       int depth, int *path, int *path_len, int max_path_len,
		       int *dep, int *n, int cap, u64 *causal, bool extra_sub)
{
	int waker = edge->tid;
	u64 work;
	struct xgf_sample prev;
	u64 w_block;

	if (waker <= 0 || waker == edge->peer ||
	    path_has(path, *path_len, waker))
		return;

	work = hop_work(edge, block_ts, extra_sub);
	*causal = xgf_sat_add(*causal, work);
	add_tid(dep, n, cap, waker);
	if (*path_len < max_path_len)
		path[(*path_len)++] = waker;

	if (depth >= XGF_MAX_HOPS || *path_len >= max_path_len)
		return;
	if (!find_block(waker, edge->begin, &w_block))
		return;
	if (!find_wake_latest(waker, w_block, edge->begin, &prev))
		return;
	walk_chain(&prev, w_block, depth + 1, path, path_len,
		   max_path_len, dep, n, cap, causal, extra_sub);
}

int xgf_cus_est_runtime(int pid, unsigned long long bufid, int tgid, int spid,
	int max_paths, int max_tasks, int ema2, int dep_frames, int dividend, int extra_sub,
	int *raw_dep, int *raw_count, int raw_cap, int *dep, int *dep_count, int dep_cap,
	int *magt, int magt_count, unsigned long long *raw, unsigned long long *ema,
	unsigned long long *deq, unsigned long long *enq,
	unsigned long long deq_start, unsigned long long deq_end,
	unsigned long long enq_start, unsigned long long enq_end,
	unsigned long long start, unsigned long long end)
{
	struct xgf_stream *s;
	u64 causal = 0, runtime, ema1, ema_out, ema2_out;
	int cpu, i, ret, n = 0, rn = 0, paths = 0;
	int capacity = clamp(min(max_tasks, dep_cap), 1, XGF_MAX_TASKS);
	u64 rblocks[XGF_ROOT_PAIRS];
	const struct xgf_sample *rwakes[XGF_ROOT_PAIRS];
	int nrb = 0, nrw = 0, bi = 0;
	int j;

	if (dep_cap <= 0 || max_tasks <= 0 || !dep || !dep_count || !raw || !ema || !deq || !enq)
		return -EINVAL;
	*dep_count = 0;
	if (raw_count)
		*raw_count = 0;
	*raw = *ema = *deq = *enq = 0;
	if (max_paths <= 0)
		max_paths = 1;
	max_paths = min(max_paths, XGF_MAX_EDGES);
	mutex_lock(&capture_lock);
	/*
	 * Frame timestamps come from cpu_clock() on the submitting CPU while
	 * local_clock() runs on the estimator CPU. Allow 1ms cross-CPU skew
	 * and never charge scheduler time beyond the current local clock.
	 */
	{
		u64 now = local_clock();

		if (!capture_start || start < capture_start || end <= start ||
		    end > now + NSEC_PER_MSEC) {
			ret = -ENODATA;
			goto out;
		}
		if (end > now)
			end = now;
		if (end <= start) {
			ret = -ENODATA;
			goto out;
		}
	}
	frame.start = start;
	frame.end = end;
	frame.scan_floor = start > XGF_DEP_LOOKBACK_NS ?
			   start - XGF_DEP_LOOKBACK_NS : 0;
	if (!frame.scan_floor || frame.scan_floor < capture_start)
		frame.scan_floor = capture_start;
	frame.ds = deq_start;
	frame.de = deq_end;
	frame.es = enq_start;
	frame.ee = enq_end;
	frame.pid = pid;
	frame.edges = frame.targets = 0;
	frame.enq = frame.deq = 0;
	frame.evt_irq = frame.evt_hrtimer = 0;
	memset(frame.runtime, 0, sizeof(frame.runtime));
	memset(frame.age, 0, sizeof(frame.age));
	add_tid(frame.target, &frame.targets, capacity, pid);
	add_tid(frame.target, &frame.targets, capacity, spid);
	for (i = 0; i < magt_count && frame.targets < capacity; i++)
		add_tid(frame.target, &frame.targets, capacity, magt[i]);
	for_each_possible_cpu(cpu) {
		ret = scan_cpu(per_cpu_ptr(&rings, cpu));
		if (ret)
			goto out;
		scan_evt_cpu(per_cpu_ptr(&evt_rings, cpu));
	}
	for (i = 0; i < frame.targets; i++)
		add_tid(dep, &n, capacity, frame.target[i]);
	sort(frame.edge, frame.edges, sizeof(frame.edge[0]), edge_cmp, NULL);

	/* Build the root wake/block pair lists for the render pid. */
	for (i = 0; i < frame.edges; i++) {
		const struct xgf_sample *e = &frame.edge[i];

		if (e->peer == -1 && e->tid == pid &&
		    e->end <= frame.end && nrb < XGF_ROOT_PAIRS)
			rblocks[nrb++] = e->end;
		else if (e->peer > 0 && e->peer == pid &&
			 e->end >= frame.start && e->end <= frame.end &&
			 nrw < XGF_ROOT_PAIRS)
			rwakes[nrw++] = e;
	}
	for (i = 0; i < nrw && paths < max_paths; i++) {
		const struct xgf_sample *e = rwakes[i];
		u64 block_ts = 0;
		bool have_block = false;
		int path[XGF_MAX_HOPS + 2];
		int plen = 1;

		while (bi < nrb && rblocks[bi] < e->end) {
			block_ts = rblocks[bi];
			have_block = true;
			bi++;
		}
		if (!have_block)
			continue;
		path[0] = pid;
		walk_chain(e, block_ts, 0, path, &plen,
			   XGF_MAX_HOPS + 2, dep, &n, capacity,
			   &causal, extra_sub);
		if (raw_dep && raw_count && raw_cap > 0 &&
		    raw_cap - rn >= plen + 1) {
			raw_dep[rn++] = -100;
			for (j = 0; j < plen; j++)
				raw_dep[rn++] = path[j];
		}
		paths++;
	}

	runtime = frame.runtime[0];
	if (extra_sub) {
		u64 sub = frame.deq > U64_MAX - frame.enq ?
			  U64_MAX : frame.deq + frame.enq;

		runtime -= min(runtime, sub);
	}
	runtime = xgf_sat_add(runtime, causal);
	/* Explicit workers can execute in parallel. Use the longest observed
	 * execution demand, rather than charging overlapping full CPU times.
	 */
	for (i = 1; i < frame.targets; i++)
		runtime = max(runtime, frame.runtime[i]);
	runtime = min(runtime, end - start);
	s = get_stream(pid, tgid, bufid);
	s->frames++;
	s->last_irq_evt = frame.evt_irq;
	s->last_hrtimer_evt = frame.evt_hrtimer;
	dividend = clamp(dividend, 1, 9);

	/*
	 * Stock fpsgo.ko computes each weighted term separately with integer
	 * division before adding:
	 *   ema = raw * dividend / 10 + ema * (10 - dividend) / 10
	 * and initialises ema = raw when the previous ema is zero.
	 */
	if (!s->ema1) {
		ema1 = runtime;
	} else {
		u64 raw_part = mul_u64_u64_div_u64(runtime, dividend, 10);
		u64 ema_part = mul_u64_u64_div_u64(s->ema1, 10 - dividend, 10);

		ema1 = xgf_sat_add(raw_part, ema_part);
	}
	s->ema1 = ema1;

	if (ema2) {
		/* Predict from the 8-frame history, then fold in this frame. */
		ema2_out = xgf_ema2_predict(&s->ema2, ema1);
		xgf_ema2_update(&s->ema2, runtime);
		xgf_ema2_mse(&s->ema2, runtime, ema1, ema2_out);
		s->ema2_ns = ema2_out;
		s->ema2.pred_ns = ema2_out;
		ema_out = ema2_out;
	} else {
		s->ema2_ns = ema1;
		ema_out = ema1;
	}
	s->ema = ema_out;
	s->end = end;
	update_history(s, clamp(dep_frames, XGF_DEP_FRAMES_MIN,
				XGF_DEP_FRAMES_MAX), dep, &n, capacity);
	*dep_count = n;
	if (raw_count)
		*raw_count = min(rn, raw_cap);
	*raw = runtime;
	*ema = ema_out;
	*deq = frame.deq;
	*enq = frame.enq;
	ret = 1; /* XGFF tests explicitly for 1 on successful estimation. */
out:
	mutex_unlock(&capture_lock);
	return ret;
}
