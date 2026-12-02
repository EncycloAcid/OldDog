// SPDX-License-Identifier: Apache-2.0
//
// olddog-binderd: user-space Android Binder daemon for rootless containers.
//
// Emulates /dev/binder, /dev/hwbinder, and /dev/vndbinder over a Unix domain
// socket + per-client shared memory (memfd_create). Supports:
//   * Context manager registration (handle 0, servicemanager)
//   * Synchronous and TF_ONE_WAY transactions (BC_TRANSACTION / BR_TRANSACTION)
//   * Replies (BC_REPLY / BR_REPLY, BR_DEAD_REPLY, BR_FAILED_REPLY)
//   * Binder object translation (BINDER_TYPE_BINDER <-> BINDER_TYPE_HANDLE)
//   * File descriptor passing (BINDER_TYPE_FD via SCM_RIGHTS)
//   * Buffer slab management (BC_FREE_BUFFER)
//   * Reference counting (BC_ACQUIRE / BC_RELEASE / BC_INCREFS / BC_DECREFS)
//   * Death notifications (BC_REQUEST_DEATH_NOTIFICATION -> BR_DEAD_BINDER)
//
// Usage: olddog-binderd --socket /path/to/socket [--ready-fd N]

#include "sys.h"
#include "binder_proto.h"

void* memcpy(void* d, const void* s, u64 n) { return mcpy(d, s, n); }
void* memset(void* d, int c, u64 n) { return mset(d, c, n); }

#define MAX_CLIENTS  128
#define MAX_NODES    512
#define MAX_HANDLES  128
#define MAX_CHUNKS   64
#define OUT_Q_CAP    65536
#define TX_STACK_MAX 64
#define MAX_WAITERS  16

typedef struct {
  u32 tid;
  u64 read_size;
  u32 write_consumed;
} Waiter;

typedef struct {
  u32 off;
  u32 len;
  int used;
} Chunk;

typedef struct {
  int used;
  u32 handle;
  int node_idx;
  u32 strong_refs;
  u32 weak_refs;
  int death_req;
  u64 death_cookie;
} HandleEntry;

typedef struct {
  int active;
  int owner;
  u64 ptr;
  u64 cookie;
  u32 strong_refs;
  u32 weak_refs;
  int txn_secctx;
} BinderNode;

typedef struct {
  int active;
  u32 id;
  i32 fd;
  u32 pid;
  u32 uid;
  i32 shm_fd;
  u8* shm_base;
  u64 client_mmap_base;
  u64 shm_size;
  Chunk chunks[MAX_CHUNKS];
  HandleEntry handles[MAX_HANDLES];
  u32 next_handle;
  u8 out_q[OUT_Q_CAP];
  u32 out_len;
  i32 out_fds[OD_BINDER_MAX_FDS];
  int out_nfds;
  Waiter waiters[MAX_WAITERS];
  int waiter_head;
  int waiter_tail;
  int wake_sent;
  int tx_q[TX_STACK_MAX];
  int tx_head;
  int tx_tail;
} Client;

static Client g_clients[MAX_CLIENTS];
static BinderNode g_nodes[MAX_NODES];
static int g_ctx_mgr = -1;
static int g_ctx_mgr_secctx = 0;
static u32 g_next_client_id = 1;
static u8 g_rx_buf[OD_BINDER_MAX_MSG];

static u32 align8(u32 v) { return (v + 7u) & ~7u; }

// ---- shared memory slab allocator per client ---------------------------------

static i64 shm_alloc(Client* c, u32 size) {
  if (size == 0) return 0;
  u32 need = align8(size);
  // First-fit scan over free gaps.
  u32 cand = 0;
  for (;;) {
    if (cand + need > c->shm_size) return -ENOMEM;
    int overlap = 0;
    for (int i = 0; i < MAX_CHUNKS; ++i) {
      if (!c->chunks[i].used) continue;
      u32 a = c->chunks[i].off, b = a + c->chunks[i].len;
      if (cand < b && cand + need > a) {
        cand = align8(b);
        overlap = 1;
        break;
      }
    }
    if (!overlap) break;
  }
  for (int i = 0; i < MAX_CHUNKS; ++i) {
    if (!c->chunks[i].used) {
      c->chunks[i].used = 1;
      c->chunks[i].off = cand;
      c->chunks[i].len = need;
      return (i64)cand;
    }
  }
  return -ENOMEM;
}

static void shm_free(Client* c, u64 client_ptr) {
  if (client_ptr < c->client_mmap_base) return;
  u64 off = client_ptr - c->client_mmap_base;
  for (int i = 0; i < MAX_CHUNKS; ++i) {
    if (c->chunks[i].used && c->chunks[i].off == off) {
      c->chunks[i].used = 0;
      return;
    }
  }
}

// ---- node & handle table helpers ---------------------------------------------

static int find_or_create_node(int owner, u64 ptr, u64 cookie) {
  for (int i = 0; i < MAX_NODES; ++i) {
    if (g_nodes[i].active && g_nodes[i].owner == owner && g_nodes[i].ptr == ptr) {
      return i;
    }
  }
  for (int i = 0; i < MAX_NODES; ++i) {
    if (!g_nodes[i].active) {
      g_nodes[i].active = 1;
      g_nodes[i].owner = owner;
      g_nodes[i].ptr = ptr;
      g_nodes[i].cookie = cookie;
      g_nodes[i].strong_refs = 0;
      g_nodes[i].weak_refs = 0;
      g_nodes[i].txn_secctx = 0;
      return i;
    }
  }
  return -1;
}

static u32 find_or_create_handle(Client* c, int node_idx) {
  for (int i = 0; i < MAX_HANDLES; ++i) {
    if (c->handles[i].used && c->handles[i].node_idx == node_idx) {
      return c->handles[i].handle;
    }
  }
  for (int i = 0; i < MAX_HANDLES; ++i) {
    if (!c->handles[i].used) {
      c->handles[i].used = 1;
      c->handles[i].handle = c->next_handle++;
      c->handles[i].node_idx = node_idx;
      c->handles[i].strong_refs = 1;
      c->handles[i].weak_refs = 0;
      c->handles[i].death_req = 0;
      c->handles[i].death_cookie = 0;
      return c->handles[i].handle;
    }
  }
  return 0;
}

static HandleEntry* find_handle(Client* c, u32 handle) {
  for (int i = 0; i < MAX_HANDLES; ++i) {
    if (c->handles[i].used && c->handles[i].handle == handle) return &c->handles[i];
  }
  return NULL;
}

// ---- output queue & flushing -------------------------------------------------

static int queue_br(Client* c, u32 cmd, const void* body, u32 body_len) {
  u32 need = 4 + body_len;
  if (c->out_len + need > OUT_Q_CAP) return -ENOMEM;
  mcpy(c->out_q + c->out_len, &cmd, 4);
  if (body_len) mcpy(c->out_q + c->out_len + 4, body, body_len);
  c->out_len += need;
  return 0;
}

static void send_wake_if_needed(Client* c) {
  if (!c->active || c->waiter_head != c->waiter_tail || c->out_len == 0 || c->wake_sent) return;
  struct od_binder_resp wake = { (i32)OD_BINDER_WAKE_MAGIC, 0, 0, 0, 0, 0 };
  write_all(c->fd, &wake, sizeof wake);
  c->wake_sent = 1;
}

static void flush_to_waiter(Client* c, u32 tid, u64 read_size, u32 write_consumed) {
  u32 to_send = c->out_len;
  if (to_send > read_size) to_send = (u32)read_size;
  struct od_binder_resp resp;
  resp.status = 0;
  resp.write_consumed = write_consumed;
  resp.read_consumed = to_send;
  resp.nfds = (u32)c->out_nfds;
  resp.tid = tid;
  resp._pad = 0;

  send_with_fds(c->fd, &resp, sizeof resp, c->out_fds, c->out_nfds);
  if (to_send > 0) write_all(c->fd, c->out_q, to_send);

  // Close our copies of transferred fds.
  for (int i = 0; i < c->out_nfds; ++i) S1(NR_close, c->out_fds[i]);
  c->out_nfds = 0;

  if (to_send < c->out_len) {
    u32 rem = c->out_len - to_send;
    mcpy(c->out_q, c->out_q + to_send, rem);
    c->out_len = rem;
  } else {
    c->out_len = 0;
  }
  c->wake_sent = 0;
}

static void flush_client(Client* c) {
  if (!c->active) return;
  while (c->waiter_head != c->waiter_tail && c->out_len > 0) {
    Waiter w = c->waiters[c->waiter_head];
    c->waiter_head = (c->waiter_head + 1) % MAX_WAITERS;
    flush_to_waiter(c, w.tid, w.read_size, w.write_consumed);
  }
  send_wake_if_needed(c);
}

static void send_simple_resp(Client* c, i32 status, u32 write_consumed, u32 tid) {
  struct od_binder_resp resp = { status, write_consumed, 0, 0, tid, 0 };
  write_all(c->fd, &resp, sizeof resp);
}

// ---- transaction delivery & object marshaling --------------------------------

#define MAX_SG_OBJS 64

static int deliver_transaction(int sender_idx, int is_reply, const struct binder_transaction_data* tr,
                               const u8* data_in, const u8* offsets_in,
                               const u8* sg_in, u32 sg_in_len,
                               i32* in_fds, int in_nfds, int* fd_cursor) {
  Client* sender = &g_clients[sender_idx];
  int target_idx = -1;
  u64 target_ptr = 0, target_cookie = 0;
  int want_secctx = 0;

  if (is_reply) {
    if (sender->tx_head == sender->tx_tail) {
      queue_br(sender, BR_FAILED_REPLY, NULL, 0);
      return 0;
    }
    target_idx = sender->tx_q[sender->tx_head];
    sender->tx_head = (sender->tx_head + 1) % TX_STACK_MAX;
    if (target_idx < 0 || target_idx >= MAX_CLIENTS || !g_clients[target_idx].active) {
      queue_br(sender, BR_DEAD_REPLY, NULL, 0);
      return 0;
    }
  } else {
    if (tr->target.handle == 0) {
      target_idx = g_ctx_mgr;
      target_ptr = 0;
      target_cookie = 0;
      want_secctx = g_ctx_mgr_secctx;
    } else {
      HandleEntry* he = find_handle(sender, tr->target.handle);
      if (!he || he->node_idx < 0 || !g_nodes[he->node_idx].active) {
        queue_br(sender, BR_DEAD_REPLY, NULL, 0);
        return 0;
      }
      BinderNode* node = &g_nodes[he->node_idx];
      target_idx = node->owner;
      target_ptr = node->ptr;
      target_cookie = node->cookie;
      want_secctx = node->txn_secctx;
    }
    if (target_idx < 0 || target_idx >= MAX_CLIENTS || !g_clients[target_idx].active) {
      queue_br(sender, BR_DEAD_REPLY, NULL, 0);
      return 0;
    }
  }

  Client* target = &g_clients[target_idx];
  u32 dsz = (u32)tr->data_size;
  u32 osz = (u32)tr->offsets_size;
  u32 dsz_aligned = align8(dsz);
  u32 osz_aligned = align8(osz);
  u32 sg_aligned = align8(sg_in_len);
  static const char kSecCtx[] = "u:r:init:s0";
  u32 secctx_alloc = (!is_reply && want_secctx) ? align8((u32)sizeof(kSecCtx)) : 0;

  i64 buf_off = shm_alloc(target, dsz_aligned + osz_aligned + sg_aligned + secctx_alloc);
  if (buf_off < 0) {
    queue_br(sender, BR_FAILED_REPLY, NULL, 0);
    return -ENOMEM;
  }

  u8* dst_data = target->shm_base + buf_off;
  u8* dst_offs = dst_data + dsz_aligned;
  u8* dst_sg   = dst_offs + osz_aligned;
  if (dsz) mcpy(dst_data, data_in, dsz);
  if (osz) mcpy(dst_offs, offsets_in, osz);

  u64 secctx_target_addr = 0;
  if (secctx_alloc) {
    u8* dst_sc = dst_sg + sg_aligned;
    mcpy(dst_sc, kSecCtx, sizeof(kSecCtx));
    secctx_target_addr = target->client_mmap_base + (u64)buf_off + dsz_aligned + osz_aligned + sg_aligned;
  }

  // Translate binder objects inside the payload (including HIDL BINDER_TYPE_PTR & BINDER_TYPE_FDA).
  u8* sg_host_ptrs[MAX_SG_OBJS];
  u64 sg_lens[MAX_SG_OBJS];
  mset(sg_host_ptrs, 0, sizeof sg_host_ptrs);
  mset(sg_lens, 0, sizeof sg_lens);
  u32 sg_pos = 0;

  u64 num_offs = osz / sizeof(u64);
  for (u64 i = 0; i < num_offs; ++i) {
    u64 obj_off;
    mcpy(&obj_off, dst_offs + i * sizeof(u64), sizeof(u64));
    if (obj_off + sizeof(struct binder_object_header) > dsz) continue;
    struct binder_object_header* hdr = (struct binder_object_header*)(dst_data + obj_off);
    switch (hdr->type) {
      case BINDER_TYPE_BINDER:
      case BINDER_TYPE_WEAK_BINDER: {
        if (obj_off + sizeof(struct flat_binder_object) > dsz) break;
        struct flat_binder_object* fp = (struct flat_binder_object*)(dst_data + obj_off);
        int nidx = find_or_create_node(sender_idx, fp->binder, fp->cookie);
        if (nidx < 0) break;
        if (fp->flags & FLAT_BINDER_FLAG_TXN_SECURITY_CTX) g_nodes[nidx].txn_secctx = 1;
        if (target_idx == sender_idx) break;
        struct binder_ptr_cookie pc = { g_nodes[nidx].ptr, g_nodes[nidx].cookie };
        if (g_nodes[nidx].weak_refs == 0) {
          g_nodes[nidx].weak_refs = 1;
          queue_br(sender, BR_INCREFS, &pc, sizeof pc);
        }
        if (fp->hdr.type == BINDER_TYPE_BINDER && g_nodes[nidx].strong_refs == 0) {
          g_nodes[nidx].strong_refs = 1;
          queue_br(sender, BR_ACQUIRE, &pc, sizeof pc);
        }
        u32 h = find_or_create_handle(target, nidx);
        fp->hdr.type = (fp->hdr.type == BINDER_TYPE_BINDER) ? BINDER_TYPE_HANDLE : BINDER_TYPE_WEAK_HANDLE;
        fp->handle = h;
        fp->cookie = 0;
        break;
      }
      case BINDER_TYPE_HANDLE:
      case BINDER_TYPE_WEAK_HANDLE: {
        if (obj_off + sizeof(struct flat_binder_object) > dsz) break;
        struct flat_binder_object* fp = (struct flat_binder_object*)(dst_data + obj_off);
        if (fp->handle == 0) break;
        HandleEntry* he = find_handle(sender, fp->handle);
        if (!he || !g_nodes[he->node_idx].active) break;
        BinderNode* node = &g_nodes[he->node_idx];
        if (node->owner == target_idx) {
          fp->hdr.type = (fp->hdr.type == BINDER_TYPE_HANDLE) ? BINDER_TYPE_BINDER : BINDER_TYPE_WEAK_BINDER;
          fp->binder = node->ptr;
          fp->cookie = node->cookie;
        } else {
          fp->handle = find_or_create_handle(target, he->node_idx);
          fp->cookie = 0;
        }
        break;
      }
      case BINDER_TYPE_FD: {
        if (obj_off + sizeof(struct flat_binder_object) > dsz) break;
        struct flat_binder_object* fp = (struct flat_binder_object*)(dst_data + obj_off);
        if (*fd_cursor < in_nfds && target->out_nfds < OD_BINDER_MAX_FDS) {
          int slot = target->out_nfds++;
          target->out_fds[slot] = in_fds[*fd_cursor];
          in_fds[*fd_cursor] = -1;
          (*fd_cursor)++;
          fp->handle = (u32)slot;
        }
        break;
      }
      case BINDER_TYPE_PTR: {
        if (obj_off + sizeof(struct binder_buffer_object) > dsz) break;
        struct binder_buffer_object* bo = (struct binder_buffer_object*)(dst_data + obj_off);
        u32 blen = (u32)bo->length;
        u32 bal = align8(blen);
        if (sg_pos + bal > sg_in_len) break;
        u8* dst_buf = dst_sg + sg_pos;
        if (blen > 0) mcpy(dst_buf, sg_in + sg_pos, blen);
        u64 target_buf_addr =
            target->client_mmap_base + (u64)buf_off + dsz_aligned + osz_aligned + sg_pos;
        bo->buffer = target_buf_addr;
        if (i < MAX_SG_OBJS) {
          sg_host_ptrs[i] = dst_buf;
          sg_lens[i] = blen;
        }
        if ((bo->flags & BINDER_BUFFER_FLAG_HAS_PARENT) && bo->parent < i &&
            bo->parent < MAX_SG_OBJS && sg_host_ptrs[bo->parent] &&
            bo->parent_offset + sizeof(u64) <= sg_lens[bo->parent]) {
          mcpy(sg_host_ptrs[bo->parent] + bo->parent_offset, &target_buf_addr, sizeof(u64));
        }
        sg_pos += bal;
        break;
      }
      case BINDER_TYPE_FDA: {
        if (obj_off + sizeof(struct binder_fd_array_object) > dsz) break;
        struct binder_fd_array_object* fda = (struct binder_fd_array_object*)(dst_data + obj_off);
        if (fda->parent < i && fda->parent < MAX_SG_OBJS && sg_host_ptrs[fda->parent] &&
            fda->parent_offset + fda->num_fds * sizeof(u32) <= sg_lens[fda->parent]) {
          u32* fd_arr = (u32*)(sg_host_ptrs[fda->parent] + fda->parent_offset);
          for (u64 k = 0; k < fda->num_fds; ++k) {
            if (*fd_cursor < in_nfds && target->out_nfds < OD_BINDER_MAX_FDS) {
              int slot = target->out_nfds++;
              target->out_fds[slot] = in_fds[*fd_cursor];
              in_fds[*fd_cursor] = -1;
              (*fd_cursor)++;
              fd_arr[k] = (u32)slot;
            }
          }
        }
        break;
      }
    }
  }

  struct binder_transaction_data out_tr;
  mset(&out_tr, 0, sizeof out_tr);
  out_tr.target.ptr = target_ptr;
  out_tr.cookie = target_cookie;
  out_tr.code = tr->code;
  out_tr.flags = tr->flags;
  out_tr.sender_pid = (i32)sender->pid;
  out_tr.sender_euid = sender->uid;
  out_tr.data_size = dsz;
  out_tr.offsets_size = osz;
  out_tr.data.ptr.buffer = target->client_mmap_base + (u64)buf_off;
  out_tr.data.ptr.offsets = osz ? (target->client_mmap_base + (u64)buf_off + dsz_aligned) : 0;

  if (is_reply) {
    queue_br(target, BR_REPLY, &out_tr, sizeof out_tr);
    queue_br(sender, BR_TRANSACTION_COMPLETE, NULL, 0);
  } else {
    if (!(tr->flags & TF_ONE_WAY)) {
      int next_tail = (target->tx_tail + 1) % TX_STACK_MAX;
      if (next_tail != target->tx_head) {
        target->tx_q[target->tx_tail] = sender_idx;
        target->tx_tail = next_tail;
      }
    }
    if (want_secctx) {
      struct binder_transaction_data_secctx sc_tr;
      sc_tr.transaction_data = out_tr;
      sc_tr.secctx = secctx_target_addr;
      queue_br(target, BR_TRANSACTION_SEC_CTX, &sc_tr, sizeof sc_tr);
    } else {
      queue_br(target, BR_TRANSACTION, &out_tr, sizeof out_tr);
    }
    queue_br(sender, BR_TRANSACTION_COMPLETE, NULL, 0);
  }

  flush_client(target);
  return 0;
}

// ---- process a client's OD_BOP_WRITE_READ payload ----------------------------

static void process_write_buffer(int cidx, const u8* buf, u32 len, i32* in_fds, int in_nfds) {
  Client* c = &g_clients[cidx];
  u32 pos = 0;
  int fd_cursor = 0;
  while (pos + 4 <= len) {
    u32 cmd;
    mcpy(&cmd, buf + pos, 4);
    pos += 4;
    switch (cmd) {
      case BC_TRANSACTION:
      case BC_REPLY:
      case BC_TRANSACTION_SG:
      case BC_REPLY_SG: {
        int is_sg = (cmd == BC_TRANSACTION_SG || cmd == BC_REPLY_SG);
        u32 hdr_sz = is_sg ? (u32)sizeof(struct binder_transaction_data_sg)
                           : (u32)sizeof(struct binder_transaction_data);
        if (pos + hdr_sz > len) { pos = len; break; }
        struct binder_transaction_data tr;
        mcpy(&tr, buf + pos, sizeof tr);
        pos += hdr_sz;
        if (pos + tr.data_size + tr.offsets_size > len) { pos = len; break; }
        const u8* data_in = buf + pos;
        pos += (u32)tr.data_size;
        const u8* offs_in = buf + pos;
        pos += (u32)tr.offsets_size;
        // Compute total aligned bytes of BINDER_TYPE_PTR scatter-gather payloads following offsets_in.
        u32 sg_len = 0;
        u64 num_offs = tr.offsets_size / sizeof(u64);
        for (u64 i = 0; i < num_offs; ++i) {
          u64 obj_off;
          mcpy(&obj_off, offs_in + i * sizeof(u64), sizeof(u64));
          if (obj_off + sizeof(struct binder_buffer_object) <= tr.data_size) {
            struct binder_buffer_object bo;
            mcpy(&bo, data_in + obj_off, sizeof bo);
            if (bo.hdr.type == BINDER_TYPE_PTR) {
              sg_len += align8((u32)bo.length);
            }
          }
        }
        if (pos + sg_len > len) { pos = len; break; }
        const u8* sg_in = buf + pos;
        pos += sg_len;
        deliver_transaction(cidx, cmd == BC_REPLY || cmd == BC_REPLY_SG, &tr, data_in, offs_in,
                            sg_in, sg_len, in_fds, in_nfds, &fd_cursor);
        break;
      }
      case BC_FREE_BUFFER: {
        if (pos + 8 > len) { pos = len; break; }
        u64 ptr;
        mcpy(&ptr, buf + pos, 8);
        pos += 8;
        shm_free(c, ptr);
        break;
      }
      case BC_INCREFS:
      case BC_ACQUIRE:
      case BC_RELEASE:
      case BC_DECREFS: {
        if (pos + 4 > len) { pos = len; break; }
        u32 handle;
        mcpy(&handle, buf + pos, 4);
        pos += 4;
        HandleEntry* he = find_handle(c, handle);
        if (he) {
          if (cmd == BC_ACQUIRE) he->strong_refs++;
          else if (cmd == BC_RELEASE && he->strong_refs > 0) he->strong_refs--;
          else if (cmd == BC_INCREFS) he->weak_refs++;
          else if (cmd == BC_DECREFS && he->weak_refs > 0) he->weak_refs--;
        }
        break;
      }
      case BC_INCREFS_DONE:
      case BC_ACQUIRE_DONE:
        pos += sizeof(struct binder_ptr_cookie);
        break;
      case BC_ENTER_LOOPER:
      case BC_REGISTER_LOOPER:
      case BC_EXIT_LOOPER:
        break;
      case BC_REQUEST_DEATH_NOTIFICATION:
      case BC_CLEAR_DEATH_NOTIFICATION: {
        if (pos + sizeof(struct binder_handle_cookie) > len) { pos = len; break; }
        struct binder_handle_cookie hc;
        mcpy(&hc, buf + pos, sizeof hc);
        pos += sizeof hc;
        HandleEntry* he = find_handle(c, hc.handle);
        if (he) {
          if (cmd == BC_REQUEST_DEATH_NOTIFICATION) {
            he->death_req = 1;
            he->death_cookie = hc.cookie;
            if (!g_nodes[he->node_idx].active) {
              queue_br(c, BR_DEAD_BINDER, &hc.cookie, sizeof hc.cookie);
            }
          } else {
            he->death_req = 0;
            queue_br(c, BR_CLEAR_DEATH_NOTIFICATION_DONE, &hc.cookie, sizeof hc.cookie);
          }
        }
        break;
      }
      case BC_DEAD_BINDER_DONE:
        pos += 8;
        break;
      default:
        // Unknown command: skip remainder safely.
        pos = len;
        break;
    }
  }
}

// ---- client lifecycle --------------------------------------------------------

static void disconnect_client(int cidx) {
  Client* c = &g_clients[cidx];
  if (!c->active) return;
  if (g_ctx_mgr == cidx) { g_ctx_mgr = -1; g_ctx_mgr_secctx = 0; }

  // Notify any callers waiting on a reply from this dying client.
  while (c->tx_head != c->tx_tail) {
    int caller_idx = c->tx_q[c->tx_head];
    c->tx_head = (c->tx_head + 1) % TX_STACK_MAX;
    if (caller_idx >= 0 && caller_idx < MAX_CLIENTS && g_clients[caller_idx].active) {
      queue_br(&g_clients[caller_idx], BR_DEAD_REPLY, NULL, 0);
      flush_client(&g_clients[caller_idx]);
    }
  }

  // Mark all nodes owned by this client dead and fire BR_DEAD_BINDER notifications.
  for (int n = 0; n < MAX_NODES; ++n) {
    if (!g_nodes[n].active || g_nodes[n].owner != cidx) continue;
    g_nodes[n].active = 0;
    for (int j = 0; j < MAX_CLIENTS; ++j) {
      if (j == cidx || !g_clients[j].active) continue;
      Client* other = &g_clients[j];
      for (int h = 0; h < MAX_HANDLES; ++h) {
        if (other->handles[h].used && other->handles[h].node_idx == n && other->handles[h].death_req) {
          other->handles[h].death_req = 0;
          u64 cookie = other->handles[h].death_cookie;
          queue_br(other, BR_DEAD_BINDER, &cookie, sizeof cookie);
          flush_client(other);
        }
      }
    }
  }

  for (int i = 0; i < c->out_nfds; ++i) S1(NR_close, c->out_fds[i]);
  if (c->shm_base) S2(NR_munmap, c->shm_base, c->shm_size);
  if (c->shm_fd >= 0) S1(NR_close, c->shm_fd);
  if (c->fd >= 0) S1(NR_close, c->fd);
  mset(c, 0, sizeof *c);
}

static void accept_client(i32 listen_fd) {
  i64 cfd = S4(NR_accept4, listen_fd, 0, 0, SOCK_CLOEXEC);
  if (cfd < 0) return;
  int slot = -1;
  for (int i = 0; i < MAX_CLIENTS; ++i) {
    if (!g_clients[i].active) { slot = i; break; }
  }
  if (slot < 0) { S1(NR_close, cfd); return; }

  i64 shm_fd = S2(NR_memfd_create, "olddog-binder", MFD_CLOEXEC);
  if (shm_fd < 0) { S1(NR_close, cfd); return; }
  if (S2(NR_ftruncate, shm_fd, OD_BINDER_SHM_SIZE) < 0) {
    S1(NR_close, shm_fd);
    S1(NR_close, cfd);
    return;
  }
  i64 base = xmmap(0, OD_BINDER_SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
  if (base < 0) {
    S1(NR_close, shm_fd);
    S1(NR_close, cfd);
    return;
  }

  Client* c = &g_clients[slot];
  mset(c, 0, sizeof *c);
  c->active = 1;
  c->id = g_next_client_id++;
  c->fd = (i32)cfd;
  c->shm_fd = (i32)shm_fd;
  c->shm_base = (u8*)base;
  c->shm_size = OD_BINDER_SHM_SIZE;
  c->next_handle = 1;

  struct od_binder_hello hello = { OD_BINDER_HELLO_MAGIC, c->id, OD_BINDER_SHM_SIZE };
  i32 sfd = (i32)shm_fd;
  if (send_with_fds(cfd, &hello, sizeof hello, &sfd, 1) < 0) {
    disconnect_client(slot);
  }
}

static void handle_client_msg(int cidx) {
  Client* c = &g_clients[cidx];
  struct od_binder_req req;
  i32 in_fds[OD_BINDER_MAX_FDS];
  int in_nfds = 0;
  i64 n = recv_with_fds(c->fd, &req, sizeof req, in_fds, OD_BINDER_MAX_FDS, &in_nfds);
  if (n != (i64)sizeof req) {
    for (int i = 0; i < in_nfds; ++i) S1(NR_close, in_fds[i]);
    disconnect_client(cidx);
    return;
  }
  c->pid = req.pid;
  c->uid = req.uid;

  if (req.payload_len > OD_BINDER_MAX_MSG) {
    for (int i = 0; i < in_nfds; ++i) S1(NR_close, in_fds[i]);
    disconnect_client(cidx);
    return;
  }
  if (req.payload_len > 0) {
    if (read_all(c->fd, g_rx_buf, req.payload_len) != (i64)req.payload_len) {
      for (int i = 0; i < in_nfds; ++i) S1(NR_close, in_fds[i]);
      disconnect_client(cidx);
      return;
    }
  }

  switch (req.op) {
    case OD_BOP_SET_MMAP_BASE:
      c->client_mmap_base = req.arg;
      send_simple_resp(c, 0, 0, req.tid);
      break;
    case OD_BOP_SET_CONTEXT_MGR:
      if (g_ctx_mgr >= 0 && g_ctx_mgr != cidx && g_clients[g_ctx_mgr].active) {
        send_simple_resp(c, -EBUSY, 0, req.tid);
      } else {
        g_ctx_mgr = cidx;
        g_ctx_mgr_secctx = (req.arg & FLAT_BINDER_FLAG_TXN_SECURITY_CTX) != 0;
        send_simple_resp(c, 0, 0, req.tid);
      }
      break;
    case OD_BOP_SET_MAX_THREADS:
    case OD_BOP_THREAD_EXIT:
      send_simple_resp(c, 0, 0, req.tid);
      break;
    case OD_BOP_WRITE_READ:
      if (req.payload_len > 0) {
        process_write_buffer(cidx, g_rx_buf, req.payload_len, in_fds, in_nfds);
      }
      if (req.read_size == 0) {
        send_simple_resp(c, 0, (u32)req.arg, req.tid);
        flush_client(c);
      } else if (c->out_len > 0) {
        // Immediate reply for the calling thread (e.g. BR_TRANSACTION_COMPLETE or pending BR_*).
        flush_to_waiter(c, req.tid, req.read_size, (u32)req.arg);
        flush_client(c);
      } else {
        int next_tail = (c->waiter_tail + 1) % MAX_WAITERS;
        if (next_tail != c->waiter_head) {
          c->waiters[c->waiter_tail].tid = req.tid;
          c->waiters[c->waiter_tail].read_size = req.read_size;
          c->waiters[c->waiter_tail].write_consumed = (u32)req.arg;
          c->waiter_tail = next_tail;
        } else {
          send_simple_resp(c, -EAGAIN, (u32)req.arg, req.tid);
        }
      }
      break;
    default:
      send_simple_resp(c, -EINVAL, 0, req.tid);
      break;
  }

  // Close any unconsumed fds.
  for (int i = 0; i < in_nfds; ++i) {
    if (in_fds[i] >= 0) S1(NR_close, in_fds[i]);
  }
}

__attribute__((used, noreturn)) void binderd_main(u64* sp) {
  int argc = (int)sp[0];
  char** argv = (char**)(sp + 1);
  const char* sock_path = "/dev/socket/olddog_binder";
  int ready_fd = -1;

  for (int i = 1; i < argc; ++i) {
    if (seq(argv[i], "--socket") && i + 1 < argc) {
      sock_path = argv[++i];
    } else if (seq(argv[i], "--ready-fd") && i + 1 < argc) {
      const char* s = argv[++i];
      int v = 0;
      while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
      ready_fd = v;
    }
  }

  i64 lfd = unix_listen(sock_path, SOCK_STREAM);
  if (lfd < 0) {
    puts2("olddog-binderd: failed to listen on ");
    puts2(sock_path);
    puts2(" (err=");
    putnum(lfd);
    puts2(")\n");
    S1(NR_exit_group, 1);
  }

  if (ready_fd >= 0) {
    char ok = '1';
    S3(NR_write, ready_fd, &ok, 1);
    S1(NR_close, ready_fd);
  }

  struct pollfd pfds[MAX_CLIENTS + 1];
  int pmap[MAX_CLIENTS + 1];
  for (;;) {
    int nfds = 0;
    pfds[nfds].fd = (i32)lfd;
    pfds[nfds].events = POLLIN;
    pfds[nfds].revents = 0;
    pmap[nfds] = -1;
    nfds++;

    for (int i = 0; i < MAX_CLIENTS; ++i) {
      if (!g_clients[i].active) continue;
      pfds[nfds].fd = g_clients[i].fd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      pmap[nfds] = i;
      nfds++;
    }

    i64 r = S5(NR_ppoll, pfds, nfds, 0, 0, 8);
    if (r < 0) {
      if (r == -EINTR) continue;
      break;
    }
    if (pfds[0].revents & POLLIN) accept_client((i32)lfd);
    for (int i = 1; i < nfds; ++i) {
      int cidx = pmap[i];
      if (!g_clients[cidx].active) continue;
      if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
        handle_client_msg(cidx);
      }
    }
  }
  S1(NR_exit_group, 0);
  __builtin_unreachable();
}

__asm__(
#if defined(__x86_64__)
    ".text\n.global _start\n_start:\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call binderd_main\n"
#else
    ".text\n.global _start\n_start:\n  mov x0, sp\n  bl binderd_main\n"
#endif
);
