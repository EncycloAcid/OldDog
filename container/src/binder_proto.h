// SPDX-License-Identifier: Apache-2.0
//
// Linux/Android 64-bit Binder ABI definitions and OldDog user-space binder
// wire protocol shared between olddog-box (client) and olddog-binderd (server).

#ifndef OLDDOG_BINDER_PROTO_H
#define OLDDOG_BINDER_PROTO_H

#include "sys.h"

#define OD_IOC(dir, type, nr, size) \
  (((u32)(dir) << 30) | ((u32)(size) << 16) | ((u32)(type) << 8) | (u32)(nr))
#define OD_IO(type, nr)         OD_IOC(0, type, nr, 0)
#define OD_IOW(type, nr, size)  OD_IOC(1, type, nr, size)
#define OD_IOR(type, nr, size)  OD_IOC(2, type, nr, size)
#define OD_IOWR(type, nr, size) OD_IOC(3, type, nr, size)

#define BINDER_CURRENT_PROTOCOL_VERSION 8

// Binder flat object types (matches <linux/android/binder.h>)
#define B_PACK_CHARS(c1, c2, c3, c4) \
  ((((u32)(c1)) << 24) | (((u32)(c2)) << 16) | (((u32)(c3)) << 8) | ((u32)(c4)))
#define B_TYPE_LARGE 0x85

enum {
  BINDER_TYPE_BINDER      = B_PACK_CHARS('s', 'b', '*', B_TYPE_LARGE),
  BINDER_TYPE_WEAK_BINDER = B_PACK_CHARS('w', 'b', '*', B_TYPE_LARGE),
  BINDER_TYPE_HANDLE      = B_PACK_CHARS('s', 'h', '*', B_TYPE_LARGE),
  BINDER_TYPE_WEAK_HANDLE = B_PACK_CHARS('w', 'h', '*', B_TYPE_LARGE),
  BINDER_TYPE_FD          = B_PACK_CHARS('f', 'd', '*', B_TYPE_LARGE),
  BINDER_TYPE_FDA         = B_PACK_CHARS('f', 'd', 'a', B_TYPE_LARGE),
  BINDER_TYPE_PTR         = B_PACK_CHARS('p', 't', '*', B_TYPE_LARGE),
};

enum {
  TF_ONE_WAY     = 0x01,
  TF_ROOT_OBJECT = 0x04,
  TF_STATUS_CODE = 0x08,
  TF_ACCEPT_FDS  = 0x10,
};

enum {
  FLAT_BINDER_FLAG_TXN_SECURITY_CTX = 0x1000,
  BINDER_BUFFER_FLAG_HAS_PARENT     = 0x01,
};

struct binder_object_header {
  u32 type;
};

struct flat_binder_object {
  struct binder_object_header hdr;
  u32 flags;
  union {
    u64 binder;
    u32 handle;
  };
  u64 cookie;
};

struct binder_fd_object {
  struct binder_object_header hdr;
  u32 pad_flags;
  union {
    u64 pad_binder;
    u32 fd;
  };
  u64 cookie;
};

struct binder_buffer_object {
  struct binder_object_header hdr;
  u32 flags;
  u64 buffer;
  u64 length;
  u64 parent;
  u64 parent_offset;
};

struct binder_fd_array_object {
  struct binder_object_header hdr;
  u32 pad;
  u64 num_fds;
  u64 parent;
  u64 parent_offset;
};

struct binder_write_read {
  u64 write_size;
  u64 write_consumed;
  u64 write_buffer;
  u64 read_size;
  u64 read_consumed;
  u64 read_buffer;
};

struct binder_version {
  i32 protocol_version;
};

struct binder_transaction_data {
  union {
    u32 handle;
    u64 ptr;
  } target;
  u64 cookie;
  u32 code;
  u32 flags;
  i32 sender_pid;
  u32 sender_euid;
  u64 data_size;
  u64 offsets_size;
  union {
    struct {
      u64 buffer;
      u64 offsets;
    } ptr;
    u8 buf[8];
  } data;
};

struct binder_transaction_data_secctx {
  struct binder_transaction_data transaction_data;
  u64 secctx;
};

struct binder_transaction_data_sg {
  struct binder_transaction_data transaction_data;
  u64 buffers_size;
};

struct binder_ptr_cookie {
  u64 ptr;
  u64 cookie;
};

struct __attribute__((packed)) binder_handle_cookie {
  u32 handle;
  u64 cookie;
};

// Binder ioctl commands
enum {
  BINDER_WRITE_READ          = OD_IOWR('b', 1, sizeof(struct binder_write_read)),
  BINDER_SET_IDLE_TIMEOUT    = OD_IOW('b', 3, sizeof(i64)),
  BINDER_SET_MAX_THREADS     = OD_IOW('b', 5, sizeof(u32)),
  BINDER_SET_IDLE_PRIORITY   = OD_IOW('b', 6, sizeof(i32)),
  BINDER_SET_CONTEXT_MGR     = OD_IOW('b', 7, sizeof(i32)),
  BINDER_THREAD_EXIT         = OD_IOW('b', 8, sizeof(i32)),
  BINDER_VERSION             = OD_IOWR('b', 9, sizeof(struct binder_version)),
  BINDER_SET_CONTEXT_MGR_EXT = OD_IOW('b', 13, sizeof(struct flat_binder_object)),
};

// Binder write commands (BC_*)
enum {
  BC_TRANSACTION                = OD_IOW('c', 0, sizeof(struct binder_transaction_data)),
  BC_REPLY                      = OD_IOW('c', 1, sizeof(struct binder_transaction_data)),
  BC_FREE_BUFFER                = OD_IOW('c', 3, sizeof(u64)),
  BC_INCREFS                    = OD_IOW('c', 4, sizeof(u32)),
  BC_ACQUIRE                    = OD_IOW('c', 5, sizeof(u32)),
  BC_RELEASE                    = OD_IOW('c', 6, sizeof(u32)),
  BC_DECREFS                    = OD_IOW('c', 7, sizeof(u32)),
  BC_INCREFS_DONE               = OD_IOW('c', 8, sizeof(struct binder_ptr_cookie)),
  BC_ACQUIRE_DONE               = OD_IOW('c', 9, sizeof(struct binder_ptr_cookie)),
  BC_REGISTER_LOOPER            = OD_IO('c', 11),
  BC_ENTER_LOOPER               = OD_IO('c', 12),
  BC_EXIT_LOOPER                = OD_IO('c', 13),
  BC_REQUEST_DEATH_NOTIFICATION = OD_IOW('c', 14, sizeof(struct binder_handle_cookie)),
  BC_CLEAR_DEATH_NOTIFICATION   = OD_IOW('c', 15, sizeof(struct binder_handle_cookie)),
  BC_DEAD_BINDER_DONE           = OD_IOW('c', 16, sizeof(u64)),
  BC_TRANSACTION_SG             = OD_IOW('c', 17, sizeof(struct binder_transaction_data_sg)),
  BC_REPLY_SG                   = OD_IOW('c', 18, sizeof(struct binder_transaction_data_sg)),
};

// Binder return commands (BR_*)
enum {
  BR_ERROR                         = OD_IOR('r', 0, sizeof(i32)),
  BR_OK                            = OD_IO('r', 1),
  BR_TRANSACTION_SEC_CTX           = OD_IOR('r', 2, sizeof(struct binder_transaction_data_secctx)),
  BR_TRANSACTION                   = OD_IOR('r', 2, sizeof(struct binder_transaction_data)),
  BR_REPLY                         = OD_IOR('r', 3, sizeof(struct binder_transaction_data)),
  BR_DEAD_REPLY                    = OD_IO('r', 5),
  BR_TRANSACTION_COMPLETE          = OD_IO('r', 6),
  BR_INCREFS                       = OD_IOR('r', 7, sizeof(struct binder_ptr_cookie)),
  BR_ACQUIRE                       = OD_IOR('r', 8, sizeof(struct binder_ptr_cookie)),
  BR_RELEASE                       = OD_IOR('r', 9, sizeof(struct binder_ptr_cookie)),
  BR_DECREFS                       = OD_IOR('r', 10, sizeof(struct binder_ptr_cookie)),
  BR_NOOP                          = OD_IO('r', 12),
  BR_SPAWN_LOOPER                  = OD_IO('r', 13),
  BR_DEAD_BINDER                   = OD_IOR('r', 15, sizeof(u64)),
  BR_CLEAR_DEATH_NOTIFICATION_DONE = OD_IOR('r', 16, sizeof(u64)),
  BR_FAILED_REPLY                  = OD_IO('r', 17),
};

// ---- OldDog user-space binder daemon wire protocol ----------------------------

#define OD_BINDER_SHM_SIZE (1024 * 1024)  // 1 MiB per-client receive buffer
#define OD_BINDER_MAX_MSG  (256 * 1024)
#define OD_BINDER_MAX_FDS  16

enum {
  OD_BOP_HELLO           = 1,  // server -> client on connect (+ shm_fd via SCM_RIGHTS)
  OD_BOP_SET_CONTEXT_MGR = 2,
  OD_BOP_SET_MAX_THREADS = 3,
  OD_BOP_THREAD_EXIT     = 4,
  OD_BOP_WRITE_READ      = 5,
  OD_BOP_SET_MMAP_BASE   = 6,  // client tells daemon its mapped virtual address
};

struct od_binder_hello {
  u32 magic;       // 0x4F444244 ("ODBD")
  u32 client_id;
  u64 shm_size;
};

#define OD_BINDER_HELLO_MAGIC 0x4F444244u
#define OD_BINDER_WAKE_MAGIC  0x57414B45u

struct od_binder_req {
  u32 op;
  u32 pid;
  u32 uid;
  u32 tid;
  u32 payload_len;   // serialized write commands + inline transaction data/offsets
  u32 _pad;
  u64 read_size;     // max bytes client wants in read_buffer
  u64 arg;           // mmap_base, max_threads, etc.
};

struct od_binder_resp {
  i32 status;        // 0 or -errno
  u32 write_consumed;
  u32 read_consumed; // bytes of BR_* commands following this header
  u32 nfds;          // number of fds sent via SCM_RIGHTS with this response
  u32 tid;           // target thread id matching od_binder_req.tid
  u32 _pad;
};

// Serialized format inside OD_BOP_WRITE_READ payload:
// Stream of BC_* commands identical to kernel binder_write_read.write_buffer,
// EXCEPT for BC_TRANSACTION / BC_REPLY / BC_TRANSACTION_SG / BC_REPLY_SG,
// where the client appends [data_size bytes][offsets_size bytes] immediately
// after the struct binder_transaction_data (so the daemon never has to read
// across process address spaces).

#endif  // OLDDOG_BINDER_PROTO_H
