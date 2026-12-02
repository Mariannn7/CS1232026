// SPDX-License-Identifier: GPL-2.0
#include <linux/bpf.h>
#include <bpf/bpf_helpers.h>
#include "opencount.h"

struct openat_ctx {
	__u64 common;
	__s32 syscall_nr;
	__u32 pad;
	__u64 dfd;
	__u64 filename;
	__u64 flags;
	__u64 mode;
};

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 1024);
	__type(key, struct comm_key);
	__type(value, __u64);
} counts SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct config);
} config SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_RINGBUF);
	__uint(max_entries, 64 * 1024);
} events SEC(".maps");

static __always_inline int comm_eq(const char *a, const char *b)
{
	for (int i = 0; i < COMM_LEN; i++) {
		if (a[i] != b[i])
			return 0;
		if (a[i] == '\0')
			return 1;
	}
	return 1;
}

SEC("tracepoint/syscalls/sys_enter_openat")
int on_openat(struct openat_ctx *ctx)
{
	struct comm_key key = {};
	struct config *cfg;
	struct event *e;
	__u64 one = 1, *cnt;
	__u32 zero = 0;

	bpf_get_current_comm(key.comm, sizeof(key.comm));

	cnt = bpf_map_lookup_elem(&counts, &key);
	if (cnt) {
		__sync_fetch_and_add(cnt, 1);
	} else if (bpf_map_update_elem(&counts, &key, &one, BPF_NOEXIST) != 0) {
		cnt = bpf_map_lookup_elem(&counts, &key);
		if (cnt)
			__sync_fetch_and_add(cnt, 1);
	}

	cfg = bpf_map_lookup_elem(&config, &zero);
	if (!cfg || !cfg->verbose || !comm_eq(key.comm, cfg->target))
		return 0;

	e = bpf_ringbuf_reserve(&events, sizeof(*e), 0);
	if (!e)
		return 0;

	e->pid = bpf_get_current_pid_tgid() >> 32;
	__builtin_memcpy(e->comm, key.comm, COMM_LEN);
	bpf_probe_read_user_str(e->path, sizeof(e->path), (const void *)ctx->filename);
	bpf_ringbuf_submit(e, 0);
	return 0;
}

char LICENSE[] SEC("license") = "GPL";
