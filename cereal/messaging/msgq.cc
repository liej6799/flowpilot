#include <iostream>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <chrono>
#include <algorithm>
#include <cstdlib>
#include <csignal>
#include <random>
#include <string>
#include <limits>

#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <unistd.h>

#include <stdio.h>

#ifdef __ANDROID__
#include <android/log.h>
#include <dlfcn.h>
#include <linux/futex.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <climits>
#include <map>
#include <mutex>
#include <thread>
#endif

#include "cereal/messaging/msgq.h"

#ifdef __ANDROID__
namespace {

#define MSGQ_ALOGI(...) __android_log_print(ANDROID_LOG_INFO, "msgq_shm", __VA_ARGS__)
#define MSGQ_ALOGW(...) __android_log_print(ANDROID_LOG_WARN, "msgq_shm", __VA_ARGS__)
#define MSGQ_ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, "msgq_shm", __VA_ARGS__)

static constexpr uint32_t MAX_MULTI_SLOTS = 64;

struct alignas(64) NotifySlot {
  std::atomic<uint32_t> seq;
};

struct GlobalNotify {
  NotifySlot slots[MAX_MULTI_SLOTS];
};

static_assert(sizeof(GlobalNotify) <= 4096, "GlobalNotify must fit in 4096-byte shm page");

static inline uint32_t current_multi_slot() {
  static thread_local uint32_t slot = []() {
    uint64_t tid = static_cast<uint64_t>(syscall(SYS_gettid));
    return static_cast<uint32_t>((tid * 2654435761ULL) >> 26) & (MAX_MULTI_SLOTS - 1);
  }();
  return slot;
}

struct ShmReq {
  uint64_t total_size;
  char name[256];
};

using ASharedMemoryCreateFn = int (*)(const char *name, size_t size);

static int create_ashmem_fd(const char *name, size_t size) {
  static ASharedMemoryCreateFn fn = reinterpret_cast<ASharedMemoryCreateFn>(
      dlsym(RTLD_DEFAULT, "ASharedMemory_create"));
  if (!fn) {
    void *h = dlopen("libandroid.so", RTLD_LAZY);
    if (h) {
      fn = reinterpret_cast<ASharedMemoryCreateFn>(dlsym(h, "ASharedMemory_create"));
    }
  }
  if (fn) {
    int fd = fn(name, size);
    if (fd >= 0) {
      return fd;
    }
    MSGQ_ALOGW("ASharedMemory_create(%s, %zu) failed errno=%d", name, size, errno);
  }
#ifdef SYS_memfd_create
  int fd = (int)syscall(SYS_memfd_create, name, 0x0001U /* MFD_CLOEXEC */);
  if (fd >= 0) {
    if (ftruncate(fd, (off_t)size) == 0) {
      return fd;
    }
    close(fd);
  }
#endif
  return -1;
}

static inline void futex_wake(std::atomic<uint32_t> *addr) {
  syscall(SYS_futex, reinterpret_cast<uint32_t *>(addr), FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
}

static inline void futex_wait(std::atomic<uint32_t> *addr, uint32_t expected, const struct timespec *rel_timeout) {
  syscall(SYS_futex, reinterpret_cast<uint32_t *>(addr), FUTEX_WAIT, expected, rel_timeout, nullptr, 0);
}

static int send_fd_over_unix(int sock, int fd_to_send) {
  char byte = (fd_to_send >= 0) ? 1 : 0;
  struct iovec iov = { &byte, 1 };
  struct msghdr msg = {};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;

  alignas(struct cmsghdr) char cbuf[CMSG_SPACE(sizeof(int))] = {};
  if (fd_to_send >= 0) {
    msg.msg_control = cbuf;
    msg.msg_controllen = sizeof(cbuf);
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &fd_to_send, sizeof(int));
  }
  ssize_t n;
  do {
    n = sendmsg(sock, &msg, MSG_NOSIGNAL);
  } while (n < 0 && errno == EINTR);
  return (n == 1) ? 0 : -1;
}

static int recv_fd_over_unix(int sock) {
  char byte = 0;
  struct iovec iov = { &byte, 1 };
  struct msghdr msg = {};
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;

  alignas(struct cmsghdr) char cbuf[CMSG_SPACE(sizeof(int))] = {};
  msg.msg_control = cbuf;
  msg.msg_controllen = sizeof(cbuf);

  ssize_t n;
  do {
    n = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
  } while (n < 0 && errno == EINTR);
  if (n != 1 || byte != 1) {
    return -1;
  }
  struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
  if (!cmsg || cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) {
    return -1;
  }
  int fd = -1;
  memcpy(&fd, CMSG_DATA(cmsg), sizeof(int));
  return fd;
}

static bool fill_broker_addr(struct sockaddr_un &addr, socklen_t &addr_len, bool use_abstract) {
  memset(&addr, 0, sizeof(addr));
  addr.sun_family = AF_UNIX;
  if (use_abstract) {
    const char *name = "ai.flow.android.msgq_shm";
    addr.sun_path[0] = '\0';
    size_t len = strlen(name);
    memcpy(addr.sun_path + 1, name, len);
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + len);
  } else {
    const char *path = "/data/data/ai.flow.android/files/app/.comma/msgq_broker.sock";
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
    addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(addr.sun_path) + 1);
  }
  return true;
}

class AndroidShmBroker {
public:
  static AndroidShmBroker &instance() {
    static AndroidShmBroker *inst = new AndroidShmBroker();
    return *inst;
  }

  void pre_fork() {
    mtx_.lock();
    global_mtx_.lock();
  }

  void parent_after_fork() {
    global_mtx_.unlock();
    mtx_.unlock();
  }

  void reset_after_fork() {
    // Child after fork(): close inherited broker listen fd and map so child becomes a clean client
    if (listen_fd_ >= 0) {
      close(listen_fd_);
      listen_fd_ = -1;
    }
    for (auto &kv : fds_) {
      if (kv.second >= 0) {
        close(kv.second);
      }
    }
    fds_.clear();
    is_broker_ = false;
    is_forked_child_ = true;
    global_notify_.store(nullptr, std::memory_order_relaxed);
    global_mtx_.unlock();
    mtx_.unlock();
  }

  int get_shm_fd(const std::string &name, size_t total_size) {
    ensure_atfork();

    {
      std::lock_guard<std::mutex> lk(mtx_);
      if (is_broker_) {
        int fd = get_or_create_locked(name, total_size);
        return (fd >= 0) ? fcntl(fd, F_DUPFD_CLOEXEC, 0) : -1;
      }
    }

    const bool prefer_broker = (!is_forked_child_) && (std::getenv("FLOWPILOT_SHM_BROKER") != nullptr);
    const int max_attempts = prefer_broker ? 20 : 120;
    for (int attempt = 0; attempt < max_attempts; attempt++) {
      int sock = connect_to_broker(true);
      if (sock < 0) {
        sock = connect_to_broker(false);
      }
      if (sock >= 0) {
        ShmReq req = {};
        req.total_size = total_size;
        strncpy(req.name, name.c_str(), sizeof(req.name) - 1);
        ssize_t sent = 0;
        const char *p = reinterpret_cast<const char *>(&req);
        while (sent < (ssize_t)sizeof(req)) {
          ssize_t r = send(sock, p + sent, sizeof(req) - sent, MSG_NOSIGNAL);
          if (r < 0 && errno == EINTR) continue;
          if (r <= 0) break;
          sent += r;
        }
        int fd = (sent == (ssize_t)sizeof(req)) ? recv_fd_over_unix(sock) : -1;
        close(sock);
        if (fd >= 0) {
          return fd;
        }
      }

      if ((prefer_broker || attempt >= 100) && try_become_broker()) {
        std::lock_guard<std::mutex> lk(mtx_);
        int fd = get_or_create_locked(name, total_size);
        return (fd >= 0) ? fcntl(fd, F_DUPFD_CLOEXEC, 0) : -1;
      }

      usleep(prefer_broker ? 10000 : 50000);
    }

    MSGQ_ALOGE("Failed to acquire ASharedMemory fd for %s", name.c_str());
    return -1;
  }

  GlobalNotify *global_notify() {
    GlobalNotify *gn = global_notify_.load(std::memory_order_acquire);
    if (gn) return gn;

    std::lock_guard<std::mutex> lk(global_mtx_);
    gn = global_notify_.load(std::memory_order_relaxed);
    if (gn) return gn;

    int fd = get_shm_fd("__global_notify__", 4096);
    if (fd < 0) return nullptr;
    void *mem = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (mem == MAP_FAILED) return nullptr;
    gn = reinterpret_cast<GlobalNotify *>(mem);
    global_notify_.store(gn, std::memory_order_release);
    return gn;
  }

private:
  static void on_pre_fork() {
    instance().pre_fork();
  }

  static void on_parent_fork() {
    instance().parent_after_fork();
  }

  static void on_child_fork() {
    instance().reset_after_fork();
  }

  void ensure_atfork() {
    std::call_once(atfork_flag_, []() {
      pthread_atfork(&AndroidShmBroker::on_pre_fork,
                     &AndroidShmBroker::on_parent_fork,
                     &AndroidShmBroker::on_child_fork);
    });
  }

  int connect_to_broker(bool use_abstract) {
    int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sock < 0) return -1;
    struct sockaddr_un addr;
    socklen_t len = 0;
    fill_broker_addr(addr, len, use_abstract);
    if (connect(sock, reinterpret_cast<struct sockaddr *>(&addr), len) == 0) {
      return sock;
    }
    close(sock);
    return -1;
  }

  bool try_become_broker() {
    std::lock_guard<std::mutex> lk(mtx_);
    if (is_broker_) return true;

    for (bool use_abstract : {true, false}) {
      int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
      if (s < 0) continue;
      struct sockaddr_un addr;
      socklen_t len = 0;
      fill_broker_addr(addr, len, use_abstract);
      if (!use_abstract) {
        unlink(addr.sun_path);
      }
      if (bind(s, reinterpret_cast<struct sockaddr *>(&addr), len) == 0 && listen(s, 64) == 0) {
        listen_fd_ = s;
        is_broker_ = true;
        MSGQ_ALOGI("Started Android ASharedMemory msgq broker (pid=%d, abstract=%d)", getpid(), use_abstract ? 1 : 0);
        std::thread(&AndroidShmBroker::serve_loop, this, s).detach();
        return true;
      }
      close(s);
    }
    return false;
  }

  int get_or_create_locked(const std::string &name, size_t total_size) {
    auto it = fds_.find(name);
    if (it != fds_.end() && it->second >= 0) {
      return it->second;
    }
    std::string ash_name = "cereal_" + name;
    int fd = create_ashmem_fd(ash_name.c_str(), total_size);
    if (fd >= 0) {
      fds_[name] = fd;
      MSGQ_ALOGI("Created ASharedMemory region '%s' (%zu bytes, fd=%d)", ash_name.c_str(), total_size, fd);
    }
    return fd;
  }

  void serve_loop(int server_fd) {
    while (true) {
      int client = accept4(server_fd, nullptr, nullptr, SOCK_CLOEXEC);
      if (client < 0) {
        if (errno == EINTR) continue;
        break;
      }
      ShmReq req = {};
      ssize_t got = 0;
      char *p = reinterpret_cast<char *>(&req);
      while (got < (ssize_t)sizeof(req)) {
        ssize_t r = recv(client, p + got, sizeof(req) - got, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += r;
      }
      if (got == (ssize_t)sizeof(req) && req.total_size > 0) {
        req.name[sizeof(req.name) - 1] = '\0';
        int fd = -1;
        {
          std::lock_guard<std::mutex> lk(mtx_);
          fd = get_or_create_locked(std::string(req.name), (size_t)req.total_size);
        }
        send_fd_over_unix(client, fd);
      }
      close(client);
    }
  }

  std::once_flag atfork_flag_;
  std::mutex mtx_;
  std::mutex global_mtx_;
  int listen_fd_ = -1;
  bool is_broker_ = false;
  bool is_forked_child_ = false;
  std::map<std::string, int> fds_;
  std::atomic<GlobalNotify *> global_notify_{nullptr};
};

}  // namespace
#endif

void sigusr2_handler(int signal) {
  assert(signal == SIGUSR2);
}

uint64_t msgq_get_uid(void){
  std::random_device rd("/dev/urandom");
  std::uniform_int_distribution<uint64_t> distribution(0, std::numeric_limits<uint32_t>::max());

  #ifdef __APPLE__
    // TODO: this doesn't work
    uint64_t uid = distribution(rd) << 32 | getpid();
  #else
    uint64_t uid = distribution(rd) << 32 | syscall(SYS_gettid);
  #endif

  return uid;
}

int msgq_msg_init_size(msgq_msg_t * msg, size_t size){
  msg->size = size;
  msg->data = new(std::nothrow) char[size];

  return (msg->data == NULL) ? -1 : 0;
}


int msgq_msg_init_data(msgq_msg_t * msg, char * data, size_t size) {
  int r = msgq_msg_init_size(msg, size);

  if (r == 0)
    memcpy(msg->data, data, size);

  return r;
}

int msgq_msg_close(msgq_msg_t * msg){
  if (msg->size > 0)
    delete[] msg->data;

  msg->size = 0;

  return 0;
}

void msgq_reset_reader(msgq_queue_t * q){
  int id = q->reader_id;
  q->read_valids[id]->store(true);
  q->read_pointers[id]->store(*q->write_pointer);
}

void msgq_wait_for_subscriber(msgq_queue_t *q){
  while (*q->num_readers == 0){
    // wait for subscriber
  }

  return;
}

int msgq_new_queue(msgq_queue_t * q, const char * path, size_t size){
  assert(size < 0xFFFFFFFF); // Buffer must be smaller than 2^32 bytes
#ifdef __ANDROID__
  size_t total_size = size + sizeof(msgq_header_t);
  std::string key = path;
  const char* prefix = std::getenv("OPENPILOT_PREFIX");
  if (prefix) {
    key = std::string(prefix) + "_" + key;
  }
  int fd = AndroidShmBroker::instance().get_shm_fd(key, total_size);
  if (fd < 0) {
    std::cout << "Warning, could not open ASharedMemory: " << key << std::endl;
    return -1;
  }
  char * mem = (char*)mmap(NULL, total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (mem == MAP_FAILED || mem == NULL) {
    return -1;
  }
#else
  std::signal(SIGUSR2, sigusr2_handler);

  std::string full_path = "/dev/shm/";
  const char* prefix = std::getenv("OPENPILOT_PREFIX");
  if (prefix) {
    full_path += std::string(prefix) + "/";
  }
  full_path += path;

  auto fd = open(full_path.c_str(), O_RDWR | O_CREAT, 0664);
  if (fd < 0) {
    std::cout << "Warning, could not open: " << full_path << std::endl;
    return -1;
  }

  int rc = ftruncate(fd, size + sizeof(msgq_header_t));
  if (rc < 0){
    close(fd);
    return -1;
  }
  char * mem = (char*)mmap(NULL, size + sizeof(msgq_header_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);

  if (mem == NULL){
    return -1;
  }
#endif
  q->mmap_p = mem;

  msgq_header_t *header = (msgq_header_t *)mem;

  // Setup pointers to header segment
  q->num_readers = reinterpret_cast<std::atomic<uint64_t>*>(&header->num_readers);
  q->write_pointer = reinterpret_cast<std::atomic<uint64_t>*>(&header->write_pointer);
  q->write_uid = reinterpret_cast<std::atomic<uint64_t>*>(&header->write_uid);
#ifdef __ANDROID__
  q->notify_seq = reinterpret_cast<std::atomic<uint32_t>*>(&header->notify_seq);
  q->single_waiters = reinterpret_cast<std::atomic<uint32_t>*>(&header->single_waiters);
  q->multi_waiter_mask = reinterpret_cast<std::atomic<uint64_t>*>(&header->multi_waiter_mask);
#endif

  for (size_t i = 0; i < NUM_READERS; i++){
    q->read_pointers[i] = reinterpret_cast<std::atomic<uint64_t>*>(&header->read_pointers[i]);
    q->read_valids[i] = reinterpret_cast<std::atomic<uint64_t>*>(&header->read_valids[i]);
    q->read_uids[i] = reinterpret_cast<std::atomic<uint64_t>*>(&header->read_uids[i]);
  }

  q->data = mem + sizeof(msgq_header_t);
  q->size = size;
  q->reader_id = -1;

  q->endpoint = path;
  q->read_conflate = false;

  return 0;
}

void msgq_close_queue(msgq_queue_t *q){
  if (q->mmap_p != NULL){
    munmap(q->mmap_p, q->size + sizeof(msgq_header_t));
  }
}


void msgq_init_publisher(msgq_queue_t * q) {
  //std::cout << "Starting publisher" << std::endl;
  uint64_t uid = msgq_get_uid();

  *q->write_uid = uid;
  *q->num_readers = 0;

  for (size_t i = 0; i < NUM_READERS; i++){
    *q->read_valids[i] = false;
    *q->read_uids[i] = 0;
  }

  q->write_uid_local = uid;
}

static void thread_signal(uint32_t tid) {
#ifdef __ANDROID__
  UNUSED(tid);
#elif !defined(SYS_tkill)
    // TODO: this won't work for multithreaded programs
    kill(tid, SIGUSR2);
#else
    syscall(SYS_tkill, tid, SIGUSR2);
#endif
}

void msgq_init_subscriber(msgq_queue_t * q) {
  assert(q != NULL);
  assert(q->num_readers != NULL);

  uint64_t uid = msgq_get_uid();

  // Get reader id
  while (true){
    uint64_t cur_num_readers = *q->num_readers;
    uint64_t new_num_readers = cur_num_readers + 1;

    // No more slots available. Reset all subscribers to kick out inactive ones
    if (new_num_readers > NUM_READERS){
      //std::cout << "Warning, evicting all subscribers!" << std::endl;
      *q->num_readers = 0;

      for (size_t i = 0; i < NUM_READERS; i++){
        *q->read_valids[i] = false;

        uint64_t old_uid = *q->read_uids[i];
        *q->read_uids[i] = 0;

        // Wake up reader in case they are in a poll
        thread_signal(old_uid & 0xFFFFFFFF);
      }

      continue;
    }

    // Use atomic compare and swap to handle race condition
    // where two subscribers start at the same time
    if (std::atomic_compare_exchange_strong(q->num_readers,
                                            &cur_num_readers,
                                            new_num_readers)){
      q->reader_id = cur_num_readers;
      q->read_uid_local = uid;

      // We start with read_valid = false,
      // on the first read the read pointer will be synchronized with the write pointer
      *q->read_valids[cur_num_readers] = false;
      *q->read_pointers[cur_num_readers] = 0;
      *q->read_uids[cur_num_readers] = uid;
      break;
    }
  }

  //std::cout << "New subscriber id: " << q->reader_id << " uid: " << q->read_uid_local << " " << q->endpoint << std::endl;
  msgq_reset_reader(q);
}

int msgq_msg_send(msgq_msg_t * msg, msgq_queue_t *q){
  // Die if we are no longer the active publisher
  if (q->write_uid_local != *q->write_uid){
    std::cout << "Killing old publisher: " << q->endpoint << std::endl;
    errno = EADDRINUSE;
    return -1;
  }

  uint64_t total_msg_size = ALIGN(msg->size + sizeof(int64_t));

  // We need to fit at least three messages in the queue,
  // then we can always safely access the last message
  assert(3 * total_msg_size <= q->size);

  uint64_t num_readers = *q->num_readers;

  uint32_t write_cycles, write_pointer;
  UNPACK64(write_cycles, write_pointer, *q->write_pointer);

  char *p = q->data + write_pointer; // add base offset

  // Check remaining space
  // Always leave space for a wraparound tag for the next message, including alignment
  int64_t remaining_space = q->size - write_pointer - total_msg_size - sizeof(int64_t);
  if (remaining_space <= 0){
    // Write -1 size tag indicating wraparound
    *(int64_t*)p = -1;

    // Invalidate all readers that are beyond the write pointer
    // TODO: should we handle the case where a new reader shows up while this is running?
    for (uint64_t i = 0; i < num_readers; i++){
      uint64_t read_pointer = *q->read_pointers[i];
      uint64_t read_cycles = read_pointer >> 32;
      read_pointer &= 0xFFFFFFFF;

      if ((read_pointer > write_pointer) && (read_cycles != write_cycles)) {
        *q->read_valids[i] = false;
      }
    }

    // Update global and local copies of write pointer and write_cycles
    write_pointer = 0;
    write_cycles = write_cycles + 1;
    PACK64(*q->write_pointer, write_cycles, write_pointer);

    // Set actual pointer to the beginning of the data segment
    p = q->data;
  }

  // Invalidate readers that are in the area that will be written
  uint64_t start = write_pointer;
  uint64_t end = ALIGN(start + sizeof(int64_t) + msg->size);

  for (uint64_t i = 0; i < num_readers; i++){
    uint32_t read_cycles, read_pointer;
    UNPACK64(read_cycles, read_pointer, *q->read_pointers[i]);

    if ((read_pointer >= start) && (read_pointer < end) && (read_cycles != write_cycles)) {
      *q->read_valids[i] = false;
    }
  }


  // Write size tag
  std::atomic<int64_t> *size_p = reinterpret_cast<std::atomic<int64_t>*>(p);
  *size_p = msg->size;

  // Copy data
  memcpy(p + sizeof(int64_t), msg->data, msg->size);
  __sync_synchronize();

  // Update write pointer
  uint32_t new_ptr = ALIGN(write_pointer + msg->size + sizeof(int64_t));
  PACK64(*q->write_pointer, write_cycles, new_ptr);

  // Notify readers (only wake threads actually waiting on this specific queue)
#ifdef __ANDROID__
  if (q->single_waiters->exchange(0, std::memory_order_seq_cst) != 0) {
    q->notify_seq->fetch_add(1, std::memory_order_release);
    futex_wake(q->notify_seq);
  }
  uint64_t mask = q->multi_waiter_mask->exchange(0, std::memory_order_seq_cst);
  if (mask != 0) {
    if (GlobalNotify *gn = AndroidShmBroker::instance().global_notify()) {
      while (mask != 0) {
        int s = __builtin_ctzll(mask);
        mask &= (mask - 1);
        gn->slots[s].seq.fetch_add(1, std::memory_order_release);
        futex_wake(&gn->slots[s].seq);
      }
    }
  }
#else
  for (uint64_t i = 0; i < num_readers; i++){
    uint64_t reader_uid = *q->read_uids[i];
    thread_signal(reader_uid & 0xFFFFFFFF);
  }
#endif

  return msg->size;
}


int msgq_msg_ready(msgq_queue_t * q){
 start:
  int id = q->reader_id;
  assert(id >= 0); // Make sure subscriber is initialized

  if (q->read_uid_local != *q->read_uids[id]){
    //std::cout << q->endpoint << ": Reader was evicted, reconnecting" << std::endl;
    msgq_init_subscriber(q);
    goto start;
  }

  // Check valid
  if (!*q->read_valids[id]){
    msgq_reset_reader(q);
    goto start;
  }

  uint32_t read_cycles, read_pointer;
  UNPACK64(read_cycles, read_pointer, *q->read_pointers[id]);
  UNUSED(read_cycles);

  uint32_t write_cycles, write_pointer;
  UNPACK64(write_cycles, write_pointer, *q->write_pointer);
  UNUSED(write_cycles);

  // Check if new message is available
  return (read_pointer != write_pointer);
}

int msgq_msg_recv(msgq_msg_t * msg, msgq_queue_t * q){
 start:
  int id = q->reader_id;
  assert(id >= 0); // Make sure subscriber is initialized

  if (q->read_uid_local != *q->read_uids[id]){
    //std::cout << q->endpoint << ": Reader was evicted, reconnecting" << std::endl;
    msgq_init_subscriber(q);
    goto start;
  }

  // Check valid
  if (!*q->read_valids[id]){
    msgq_reset_reader(q);
    goto start;
  }

  uint32_t read_cycles, read_pointer;
  UNPACK64(read_cycles, read_pointer, *q->read_pointers[id]);

  uint32_t write_cycles, write_pointer;
  UNPACK64(write_cycles, write_pointer, *q->write_pointer);
  UNUSED(write_cycles);

  char * p = q->data + read_pointer;

  // Check if new message is available
  if (read_pointer == write_pointer) {
    msg->size = 0;
    return 0;
  }

  // Read potential message size
  std::atomic<int64_t> *size_p = reinterpret_cast<std::atomic<int64_t>*>(p);
  std::int64_t size = *size_p;

  // Check if the size that was read is valid
  if (!*q->read_valids[id]){
    msgq_reset_reader(q);
    goto start;
  }

  // If size is -1 the buffer was full, and we need to wrap around
  if (size == -1){
    read_cycles++;
    PACK64(*q->read_pointers[id], read_cycles, 0);
    goto start;
  }

  // crashing is better than passing garbage data to the consumer
  // the size will have weird value if it was overwritten by data accidentally
  assert((uint64_t)size < q->size);
  assert(size > 0);

  uint32_t new_read_pointer = ALIGN(read_pointer + sizeof(std::int64_t) + size);

  // If conflate is true, check if this is the latest message, else start over
  if (q->read_conflate){
    if (new_read_pointer != write_pointer){
      // Update read pointer
      PACK64(*q->read_pointers[id], read_cycles, new_read_pointer);
      goto start;
    }
  }

  // Copy message
  if (msgq_msg_init_size(msg, size) < 0)
    return -1;

  __sync_synchronize();
  memcpy(msg->data, p + sizeof(int64_t), size);
  __sync_synchronize();

  // Update read pointer
  PACK64(*q->read_pointers[id], read_cycles, new_read_pointer);

  // Check if the actual data that was copied is valid
  if (!*q->read_valids[id]){
    msgq_msg_close(msg);
    msgq_reset_reader(q);
    goto start;
  }


  return msg->size;
}



int msgq_poll(msgq_pollitem_t * items, size_t nitems, int timeout){
  int num = 0;

  // Check if messages ready
  for (size_t i = 0; i < nitems; i++) {
    items[i].revents = msgq_msg_ready(items[i].q);
    if (items[i].revents) num++;
  }

#ifdef __ANDROID__
  if (num > 0 || timeout == 0) {
    return num;
  }

  auto now_ns = []() -> int64_t {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
  };

  const int64_t deadline_ns = (timeout > 0) ? (now_ns() + (int64_t)timeout * 1000000LL) : -1;

  if (nitems == 0) {
    int ms = (timeout < 0) ? 100 : timeout;
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, nullptr);
    return 0;
  }

  GlobalNotify *gn = (nitems > 1) ? AndroidShmBroker::instance().global_notify() : nullptr;
  const uint32_t slot = (gn != nullptr) ? current_multi_slot() : 0;
  const uint64_t slot_bit = (gn != nullptr) ? (1ULL << slot) : 0;

  while (num == 0) {
    int64_t wait_ns = 100000000LL; // 100ms chunk when blocking indefinitely
    if (deadline_ns >= 0) {
      wait_ns = deadline_ns - now_ns();
      if (wait_ns <= 0) {
        break;
      }
    }
    struct timespec rel_ts = { (time_t)(wait_ns / 1000000000LL), (long)(wait_ns % 1000000000LL) };

    if (nitems == 1) {
      std::atomic<uint32_t> *seq_ptr = items[0].q->notify_seq;
      uint32_t seq = seq_ptr->load(std::memory_order_acquire);
      items[0].q->single_waiters->exchange(1, std::memory_order_seq_cst);
      if (msgq_msg_ready(items[0].q)) {
        items[0].revents = 1;
        num = 1;
        break;
      }
      futex_wait(seq_ptr, seq, &rel_ts);
    } else if (gn) {
      std::atomic<uint32_t> *sseq_ptr = &gn->slots[slot].seq;
      uint32_t sseq = sseq_ptr->load(std::memory_order_acquire);
      for (size_t i = 0; i < nitems; i++) {
        items[i].q->multi_waiter_mask->fetch_or(slot_bit, std::memory_order_seq_cst);
      }
      for (size_t i = 0; i < nitems; i++) {
        if (items[i].revents == 0 && msgq_msg_ready(items[i].q)) {
          items[i].revents = 1;
          num++;
        }
      }
      if (num > 0) break;
      futex_wait(sseq_ptr, sseq, &rel_ts);
    } else {
      struct timespec short_ts = { 0, std::min<long>(wait_ns, 2000000L) };
      nanosleep(&short_ts, nullptr);
    }

    for (size_t i = 0; i < nitems; i++) {
      if (items[i].revents == 0 && msgq_msg_ready(items[i].q)) {
        items[i].revents = 1;
        num++;
      }
    }

    if (timeout == -1 && num == 0) {
      // Allow caller to check signals/exit periodically when blocking forever
      continue;
    }
  }

  return num;
#else
  int ms = (timeout == -1) ? 100 : timeout;
  struct timespec ts;
  ts.tv_sec = ms / 1000;
  ts.tv_nsec = (ms % 1000) * 1000 * 1000;


  while (num == 0) {
    int ret;

    ret = nanosleep(&ts, &ts);

    // Check if messages ready
    for (size_t i = 0; i < nitems; i++) {
      if (items[i].revents == 0 && msgq_msg_ready(items[i].q)){
        num += 1;
        items[i].revents = 1;
      }
    }

    // exit if we had a timeout and the sleep finished
    if (timeout != -1 && ret == 0){
      break;
    }
  }

  return num;
#endif
}

bool msgq_all_readers_updated(msgq_queue_t *q) {
  uint64_t num_readers = *q->num_readers;
  for (uint64_t i = 0; i < num_readers; i++) {
    if (*q->read_valids[i] && *q->write_pointer != *q->read_pointers[i]) {
      return false;
    }
  }
  return num_readers > 0;
}
