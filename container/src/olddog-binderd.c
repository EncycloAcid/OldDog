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

#define MAX_CLIENTS 64
#define MAX_NODES   256
#define MAX_HANDLES 128
#define MAX_CHUNKS  64
#define OUT_Q_CAP   65536
#define TX_STACK_MAX 16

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
  int waiting_read;
  u64 wait_read_size;
  u32 wait_write_consumed;
  int tx_stack[TX_STACK_MAX];
  int tx_sp;
} Client;

static Client g_clients[MAX_CLIENTS];
static BinderNode g_nodes[MAX_NODES];
static int g_ctx_mgr = -1;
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

static void flush_client(Client* c) {
  if (!c->active || !c->waiting_read) return;
  if (c->out_len == 0 && c->wait_read_size > 0) return;
  u32 to_send = c->out_len;
  if (to_send > c->wait_read_size) to_send = (u32)c->wait_read_size;
  struct od_binder_resp resp;
  resp.status = 0;
  resp.write_consumed = c->wait_write_consumed;
  resp.read_consumed = to_send;
  resp.nfds = (u32)c->out_nfds;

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
  c->waiting_read = 0;
  c->wait_read_size = 0;
  c->wait_write_consumed = 0;
}

static void send_simple_resp(Client* c, i32 status, u32 write_consumed) {
  struct od_binder_resp resp = { status, write_consumed, 0, 0 };
  write_all(c->fd, &resp, sizeof resp);
}

// ---- transaction delivery & object marshaling --------------------------------

static int deliver_transaction(int sender_idx, int is_reply, const struct binder_transaction_data* tr,
                               const u8* data_in, const u8* offsets_in,
                               i32* in_fds, int in_nfds, int* fd_cursor) {
  Client* sender = &g_clients[sender_idx];
  int target_idx = -1;
  u64 target_ptr = 0, target_cookie = 0;

  if (is_reply) {
    if (sender->tx_sp <= 0) {
      queue_br(sender, BR_FAILED_REPLY, NULL, 0);
      return 0;
    }
    target_idx = sender->tx_stack[--sender->tx_sp];
    if (target_idx < 0 || target_idx >= MAX_CLIENTS || !g_clients[target_idx].active) {
      queue_br(sender, BR_DEAD_REPLY, NULL, 0);
      return 0;
    }
  } else {
    if (tr->target.handle == 0) {
      target_idx = g_ctx_mgr;
      target_ptr = 0;
      target_cookie = 0;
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
  i64 buf_off = shm_alloc(target, dsz_aligned + osz);
  if (buf_off < 0) {
    queue_br(sender, BR_FAILED_REPLY, NULL, 0);
    return -ENOMEM;
  }

  u8* dst_data = target->shm_base + buf_off;
  u8* dst_offs = dst_data + dsz_aligned;
  if (dsz) mcpy(dst_data, data_in, dsz);
  if (osz) mcpy(dst_offs, offsets_in, osz);

  // Translate flat_binder_object entries inside the payload.
  u64 num_offs = osz / sizeof(u64);
  for (u64 i = 0; i < num_offs; ++i) {
    u64 obj_off;
    mcpy(&obj_off, dst_offs + i * sizeof(u64), sizeof(u64));
    if (obj_off + sizeof(struct flat_binder_object) > dsz) continue;
    struct flat_binder_object* fp = (struct flat_binder_object*)(dst_data + obj_off);
    switch (fp->hdr.type) {
      case BINDER_TYPE_BINDER:
      case BINDER_TYPE_WEAK_BINDER: {
        int nidx = find_or_create_node(sender_idx, fp->binder, fp->cookie);
        if (nidx < 0) break;
        if (target_idx == sender_idx) {
          // Loopback to self: keep as BINDER_TYPE_BINDER.
          break;
        }
        u32 h = find_or_create_handle(target, nidx);
        fp->hdr.type = (fp->hdr.type == BINDER_TYPE_BINDER) ? BINDER_TYPE_HANDLE : BINDER_TYPE_WEAK_HANDLE;
        fp->handle = h;
        fp->cookie = 0;
        break;
      }
      case BINDER_TYPE_HANDLE:
      case BINDER_TYPE_WEAK_HANDLE: {
        int nidx = -1;
        if (fp->handle == 0) {
          // Handle 0 is always context manager in every process.
          break;
        }
        HandleEntry* he = find_handle(sender, fp->handle);
        if (!he || !g_nodes[he->node_idx].active) break;
        nidx = he->node_idx;
        BinderNode* node = &g_nodes[nidx];
        if (node->owner == target_idx) {
          fp->hdr.type = (fp->hdr.type == BINDER_TYPE_HANDLE) ? BINDER_TYPE_BINDER : BINDER_TYPE_WEAK_BINDER;
          fp->binder = node->ptr;
          fp->cookie = node->cookie;
        } else {
          fp->handle = find_or_create_handle(target, nidx);
          fp->cookie = 0;
        }
        break;
      }
      case BINDER_TYPE_FD: {
        if (*fd_cursor < in_nfds && target->out_nfds < OD_BINDER_MAX_FDS) {
          int slot = target->out_nfds++;
          target->out_fds[slot] = in_fds[*fd_cursor];
          in_fds[*fd_cursor] = -1;  // ownership transferred to target->out_fds
          (*fd_cursor)++;
          // Store the SCM_RIGHTS slot index; box.c in target patches it to the real fd.
          fp->handle = (u32)slot;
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
      if (target->tx_sp < TX_STACK_MAX) target->tx_stack[target->tx_sp++] = sender_idx;
    }
    queue_br(target, BR_TRANSACTION, &out_tr, sizeof out_tr);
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
        deliver_transaction(cidx, cmd == BC_REPLY || cmd == BC_REPLY_SG, &tr, data_in, offs_in,
                            in_fds, in_nfds, &fd_cursor);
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
  if (g_ctx_mgr == cidx) g_ctx_mgr = -1;

  // Notify any callers waiting on a reply from this dying client.
  while (c->tx_sp > 0) {
    int caller_idx = c->tx_stack[--c->tx_sp];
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
      send_simple_resp(c, 0, 0);
      break;
    case OD_BOP_SET_CONTEXT_MGR:
      if (g_ctx_mgr >= 0 && g_ctx_mgr != cidx && g_clients[g_ctx_mgr].active) {
        send_simple_resp(c, -EBUSY, 0);
      } else {
        g_ctx_mgr = cidx;
        send_simple_resp(c, 0, 0);
      }
      break;
    case OD_BOP_SET_MAX_THREADS:
    case OD_BOP_THREAD_EXIT:
      send_simple_resp(c, 0, 0);
      break;
    case OD_BOP_WRITE_READ:
      if (req.payload_len > 0) {
        process_write_buffer(cidx, g_rx_buf, req.payload_len, in_fds, in_nfds);
      }
      c->waiting_read = 1;
      c->wait_read_size = req.read_size;
      c->wait_write_consumed = (u32)req.arg;  // original write_size
      if (req.read_size == 0 || c->out_len > 0) {
        flush_client(c);
      }
      break;
    default:
      send_simple_resp(c, -EINVAL, 0);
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

    struct timespec idle_ts = { 0, 15000000 };  // 15ms wakeup for multi-threaded Binder clients
    i64 r = S5(NR_ppoll, pfds, nfds, &idle_ts, 0, 8);
    if (r < 0) {
      if (r == -EINTR) continue;
      break;
    }
    if (r == 0) {
      for (int i = 0; i < MAX_CLIENTS; ++i) {
        Client* c = &g_clients[i];
        if (c->active && c->waiting_read && c->out_len == 0 && c->wait_write_consumed == 0) {
          flush_client(c);
        }
      }
      continue;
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
