#include "vm_internal.h"

#if defined(_WIN32) || defined(__CYGWIN__)
static int g_csg_wsa_ready = 0;
static void csg_wsa_ensure(void) {
    if (!g_csg_wsa_ready) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) == 0) g_csg_wsa_ready = 1;
    }
}
static volatile LONG g_r3_http_started = 0;
volatile LONG g_r3_http_served = 0;
static volatile LONG g_r3_req_seq = 0;
static volatile LONG g_r3_resp_seq = 0;
static char g_r3_req_method[16] = "GET";
static char g_r3_req_path[256] = "/";
static int g_r3_resp_status = 404;
static char g_r3_resp_body[8192] = "not found";
static DWORD WINAPI r3_http_thread(LPVOID arg) {
    (void)arg;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) return 0;
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(8080);
    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0) { closesocket(ls); return 0; }
    if (listen(ls, 8) != 0) { closesocket(ls); return 0; }
    for (;;) {
        SOCKET cs = accept(ls, NULL, NULL);
        if (cs == INVALID_SOCKET) break;
        char req[4096];
        int n = 0;
        while (n < (int)sizeof(req) - 1) {
            int r = recv(cs, req + n, (int)sizeof(req) - 1 - n, 0);
            if (r <= 0) break;
            n += r;
            req[n] = 0;
            if (strstr(req, "\r\n\r\n")) break;
        }
        char method[16] = "GET", path[256] = "/";
        if (sscanf(req, "%15s %255s", method, path) != 2) { method[0] = 0; path[0] = 0; }
        char *q = strchr(path, '?');
        if (q) *q = 0;
        strncpy(g_r3_req_method, method, sizeof(g_r3_req_method) - 1);
        g_r3_req_method[sizeof(g_r3_req_method) - 1] = 0;
        strncpy(g_r3_req_path, path, sizeof(g_r3_req_path) - 1);
        g_r3_req_path[sizeof(g_r3_req_path) - 1] = 0;
        LONG seq = InterlockedIncrement(&g_r3_req_seq);
        for (int i = 0; i < 500; i++) {
            if (InterlockedCompareExchange(&g_r3_resp_seq, seq, seq) == seq) break;
            Sleep(10);
        }
        int status = 503;
        const char *body = "dispatcher timeout";
        if (InterlockedCompareExchange(&g_r3_resp_seq, seq, seq) == seq) {
            status = g_r3_resp_status;
            body = g_r3_resp_body;
        }
        char resp[8704];
        int blen = (int)strlen(body);
        int rlen = snprintf(resp, sizeof(resp),
            "HTTP/1.1 %s\r\nContent-Type: text/plain;charset=UTF-8\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s",
            status == 200 ? "200 OK" : (status == 404 ? "404 Not Found" : "503 Service Unavailable"), blen, body);
        if (rlen > (int)sizeof(resp)) rlen = (int)sizeof(resp);
        send(cs, resp, rlen, 0);
        closesocket(cs);
        if (status == 200) InterlockedExchange(&g_r3_http_served, 1);
    }
    closesocket(ls);
    return 0;
}
void start_r3_http_server_once(void) {
    if (InterlockedCompareExchange(&g_r3_http_started, 1, 0) != 0) return;
    HANDLE th = CreateThread(NULL, 0, r3_http_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
}
void csgv_wait_http_if_needed(void) {
    if (g_r3_http_started == 0) return;
    for (int i = 0; i < 600; i++) {
        if (g_r3_http_served != 0) break;
        Sleep(50);
    }
    Sleep(250);
}
#else
void start_r3_http_server_once(void) {}
void csgv_wait_http_if_needed(void) {}
#endif

#if defined(_WIN32) || defined(__CYGWIN__)
static CRITICAL_SECTION g_vm_cs;
static int g_vm_cs_init = 0;
static DWORD g_csgv_tls_idx = TLS_OUT_OF_INDEXES;
volatile int g_r3_stopping = 0;
volatile LONG g_vm_waiters = 0;
/* 每次成功获取 VM 锁递增：让出时据此判断等待者是否已真正接手 */
volatile LONG g_vm_lock_gen = 0;

CsgvThreadState *csgv_tls_get(void) {
    if (g_csgv_tls_idx == TLS_OUT_OF_INDEXES) return NULL;
    return (CsgvThreadState *)TlsGetValue(g_csgv_tls_idx);
}
static void csgv_tls_set(CsgvThreadState *ts) {
    if (g_csgv_tls_idx == TLS_OUT_OF_INDEXES) g_csgv_tls_idx = TlsAlloc();
    TlsSetValue(g_csgv_tls_idx, ts);
}
static void vm_sched_init_cs(void) {
    if (!g_vm_cs_init) {
        InitializeCriticalSection(&g_vm_cs);
        g_vm_cs_init = 1;
    }
}
static void vm_lock_acquire(Vm *vm) {
    vm_sched_init_cs();
    InterlockedIncrement(&g_vm_waiters);
    EnterCriticalSection(&g_vm_cs);
    InterlockedDecrement(&g_vm_waiters);
    g_vm_lock_gen++;
    CsgvThreadState *ts = csgv_tls_get();
    if (ts) {
        ts->holds_lock = 1;
        vm->active_ts = ts;
        vm->frame_depth = ts->frame_depth;
    }
}
static void vm_lock_release(Vm *vm) {
    (void)vm;
    CsgvThreadState *ts = csgv_tls_get();
    if (ts && ts->holds_lock) {
        LeaveCriticalSection(&g_vm_cs);
        ts->holds_lock = 0;
    }
}
static void vm_thread_save(Vm *vm, CsgvThreadState *ts) {
    int n = vm->frame_count;
    if (n < 0) n = 0;
    if (n > CSGV_THREAD_SNAP_CAP) n = CSGV_THREAD_SNAP_CAP;
    ts->frame_count = n;
    if (n > 0) memcpy(ts->frames, vm->frames, (size_t)n * sizeof(Frame));
    /* cur_at 是“当前指令偏移”，调用帧压栈时会作为新帧的 caller_at 保存；
       线程切换不隔离会让恢复后的线程把别的线程的 pc 记成 caller_at。 */
    ts->saved_cur_at = vm->cur_at;
    vm->frame_count = 0;
}
static void vm_thread_restore(Vm *vm, CsgvThreadState *ts) {
    int n = ts->frame_count;
    if (n > CSGV_THREAD_SNAP_CAP) n = CSGV_THREAD_SNAP_CAP;
    if (n > 0) memcpy(vm->frames, ts->frames, (size_t)n * sizeof(Frame));
    vm->cur_at = ts->saved_cur_at;
    vm->frame_count = n;
    ts->frame_count = 0;
}
int vm_sched_quantum_expired(Vm *vm) {
    CsgvThreadState *ts = csgv_tls_get();
    if (!ts || ts->vm != vm) return 0;
    if (ts->is_main) return 0; /* 主线程不自我抢占；仅在显式阻塞点让出 */
    if ((++ts->ticks & 255) != 0) return 0;
    DWORD now = GetTickCount();
    if (ts->last_yield_tick == 0) { ts->last_yield_tick = now; return 0; }
    if (now - ts->last_yield_tick < 8) return 0;
    ts->last_yield_tick = now;
    return 1;
}
int vm_block_begin(Vm *vm) {
    CsgvThreadState *ts = csgv_tls_get();
    if (!ts || !ts->holds_lock) return 0;
    if (ts->vm != vm) return 0;
    vm_thread_save(vm, ts);
    vm_lock_release(vm);
    return 1;
}
void vm_block_end(Vm *vm, int token) {
    CsgvThreadState *ts = csgv_tls_get();
    if (!token || !ts) return;
    vm_lock_acquire(vm);
    vm_thread_restore(vm, ts);
}
#else
static CsgvThreadState *tls_ts = NULL;
volatile int g_r3_stopping = 0;
int vm_sched_quantum_expired(Vm *vm) { (void)vm; return 0; }
int vm_block_begin(Vm *vm) { (void)vm; return 0; }
void vm_block_end(Vm *vm, int token) { (void)vm; (void)token; }
#endif

#if defined(_WIN32) || defined(__CYGWIN__)
static int g_nio_wsa_started = 0;
int g_nio_server_bound = 0;
static void nio_wsa_init(void) {
    if (!g_nio_wsa_started) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) g_nio_wsa_started = 1;
    }
}

/* J4-B 约定：默认 legacy 模式保持旧的假 NIO 行为（与 C HTTP 线程共用 8080 端口约束兼容）；
   CSG_R3_LEGACY=0 时启用真实 ServerSocketChannel/Selector/SocketChannel 适配。 */
int nio_real_enabled(void) {
    const char *v = getenv("CSG_R3_LEGACY");
    return v && strcmp(v, "0") == 0;
}

int nio_obj_valid_fd(Vm *vm, int h, SOCKET *out) {
    Obj *o = heap_get(vm, h);
    if (!o) return 0;
    if (o->native_handle == -1) return 0;
    if (out) *out = (SOCKET)o->native_handle;
    return 1;
}

void nio_set_fd(Vm *vm, int h, SOCKET s) {
    Obj *o = heap_get(vm, h);
    if (o) o->native_handle = (intptr_t)s;
}

int nio_new_inet_addr(Vm *vm, int port) {
    int h = alloc_fake_instance(vm, "java/net/InetSocketAddress");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (o) {
        o->native_fd = port;
        o->native_aux = port;
        o->native_handle = -1;
        o->length = 0;
    }
    return h;
}

int nio_new_server_channel(Vm *vm) {
    int h = alloc_fake_instance(vm, "java/nio/channels/ServerSocketChannel");
    if (h < 0) return -1;
    if (!nio_real_enabled()) return h;
    nio_wsa_init();
    csg_wsa_ensure(); SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        fprintf(stderr, "[nio-stage] open-server-failed err=%d\n", WSAGetLastError());
        return h;
    }
    nio_set_fd(vm, h, s);
    Obj *o = heap_get(vm, h);
    if (o) o->native_fd = 0;
    return h;
}

static int nio_new_socket_channel(Vm *vm, SOCKET cs) {
    int h = alloc_fake_instance(vm, "java/nio/channels/SocketChannel");
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (o) {
        o->native_handle = (intptr_t)cs;
        o->native_aux = (cs != INVALID_SOCKET) ? 1 : 0;
    }
    return h;
}

int nio_new_client_socket_channel(Vm *vm) {
    int h = alloc_fake_instance(vm, "java/nio/channels/SocketChannel");
    if (h < 0) return -1;
    if (!nio_real_enabled()) return h;
    nio_wsa_init();
    csg_wsa_ensure();
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    Obj *o = heap_get(vm, h);
    if (o) {
        o->native_handle = (s != INVALID_SOCKET) ? (intptr_t)s : -1;
        o->native_aux = 0;
    }
    return h;
}

/* 返回 1=连接成功，0=已抛 Java 异常并转入 catch，-1=未捕获异常/致命错误 */
int nio_socket_connect(Vm *vm, int ch_h, int addr_h, uint32_t call_pc) {
    Obj *co = heap_get(vm, ch_h);
    Obj *ao = heap_get(vm, addr_h);
    if (!co || !ao)
        return throw_exception_at(vm, vm_alloc_exception(vm, "java/net/SocketException"), call_pc);
    nio_wsa_init();
    SOCKET s = (co->native_handle != -1) ? (SOCKET)co->native_handle : INVALID_SOCKET;
    if (s == INVALID_SOCKET) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET)
            return throw_exception_at(vm, vm_alloc_exception(vm, "java/net/SocketException"), call_pc);
        co->native_handle = (intptr_t)s;
    }
    int port = (ao->native_fd > 0) ? ao->native_fd : ao->native_aux;
    const char *host = (ao->text && ao->text[0]) ? ao->text : "127.0.0.1";
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons((u_short)port);
    unsigned long ip = inet_addr(host);
    if (ip == INADDR_NONE && strcmp(host, "255.255.255.255") != 0) {
        struct hostent *he = gethostbyname(host);
        if (!he || !he->h_addr_list || !he->h_addr_list[0])
            return throw_exception_at(vm, vm_alloc_exception(vm, "java/net/UnknownHostException"), call_pc);
        memcpy(&sin.sin_addr, he->h_addr_list[0], 4);
    } else {
        sin.sin_addr.s_addr = ip;
    }
    int tk = vm_block_begin(vm);
    int rr = connect(s, (struct sockaddr *)&sin, sizeof(sin));
    int werr = (rr != 0) ? WSAGetLastError() : 0;
    vm_block_end(vm, tk);
    if (rr != 0) {
        const char *cls = (werr == WSAETIMEDOUT) ? "java/net/SocketTimeoutException" : "java/net/ConnectException";
        return throw_exception_at(vm, vm_alloc_exception(vm, cls), call_pc);
    }
    co->native_aux = 1;
    fprintf(stderr, "[nio-stage] client-connect channel=%d host=%s port=%d\n", ch_h, host, port);
    fflush(stderr);
    return 1;
}

int nio_new_selector(Vm *vm) {
    int h = alloc_fake_instance(vm, "java/nio/channels/Selector");
    if (h < 0) return -1;
    CsgvSelectorState *st = (CsgvSelectorState *)calloc(1, sizeof(CsgvSelectorState));
    if (!st) return -1;
    Obj *o = heap_get(vm, h);
    if (o) o->native_ptr = st;
    return h;
}

int nio_server_bind(Vm *vm, int ch_h, int port, int backlog, int *out_port) {
    Obj *o = heap_get(vm, ch_h);
    if (!o) return -1;
    if (port <= 0) port = 8080;
    if (backlog <= 0) backlog = 128;
    nio_wsa_init();
    SOCKET s = (o->native_handle != -1) ? (SOCKET)o->native_handle : INVALID_SOCKET;
    if (s == INVALID_SOCKET) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == INVALID_SOCKET) {
            fprintf(stderr, "[nio-stage] bind-socket-failed port=%d err=%d\n", port, WSAGetLastError());
            return -1;
        }
        o->native_handle = (intptr_t)s;
    }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((u_short)port);
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = WSAGetLastError();
        fprintf(stderr, "[nio-stage] bind-failed port=%d err=%d\n", port, err);
        return -1;
    }
    if (listen(s, backlog) != 0) {
        int err = WSAGetLastError();
        fprintf(stderr, "[nio-stage] listen-failed port=%d err=%d\n", port, err);
        return -1;
    }
    struct sockaddr_in local;
    int llen = (int)sizeof(local);
    if (getsockname(s, (struct sockaddr *)&local, &llen) == 0)
        o->native_fd = ntohs(local.sin_port);
    else
        o->native_fd = port;
    if (out_port) *out_port = o->native_fd;
    g_nio_server_bound = o->native_fd;
    fprintf(stderr, "[nio-stage] server-bind port=%d fd=%lld backlog=%d\n",
            o->native_fd, (long long)(intptr_t)s, backlog);
    fflush(stderr);
    return 0;
}

int nio_server_accept(Vm *vm, int ch_h, int block) {
    Obj *o = heap_get(vm, ch_h);
    if (!o || o->native_handle == -1) return -1;
    SOCKET ls = (SOCKET)o->native_handle;
    for (;;) {
        /* Cygwin w32api 下 ioctlsocket(FIONBIO) 可能返回 WSAEOPNOTSUPP，
           改为 select 轮询可读后再 accept，避免阻塞持锁。 */
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ls, &rfds);
        TIMEVAL _tv;
        _tv.tv_sec = 0; _tv.tv_usec = 0;
        int _sr = select(0, &rfds, NULL, NULL, &_tv);
        if (_sr < 0) {
            int err = WSAGetLastError();
            fprintf(stderr, "[nio-stage] accept-select-failed err=%d\n", err);
            fflush(stderr);
            return -1;
        }
        if (_sr == 0) {
            if (!block) return -1;
            if (g_r3_stopping) return -1;
            int tk = vm_block_begin(vm);
            Sleep(10);
            vm_block_end(vm, tk);
            continue;
        }
        struct sockaddr_in peer;
        int plen = (int)sizeof(peer);
        SOCKET cs = accept(ls, (struct sockaddr *)&peer, &plen);
        if (cs != INVALID_SOCKET) {
            int h = nio_new_socket_channel(vm, cs);
            fprintf(stderr, "[nio-stage] accept channel=%d fd=%lld peer=%u.%u.%u.%u:%u\n",
                    h, (long long)(intptr_t)cs,
                    (unsigned)(peer.sin_addr.s_addr & 0xff),
                    (unsigned)((peer.sin_addr.s_addr >> 8) & 0xff),
                    (unsigned)((peer.sin_addr.s_addr >> 16) & 0xff),
                    (unsigned)((peer.sin_addr.s_addr >> 24) & 0xff),
                    (unsigned)ntohs(peer.sin_port));
            fflush(stderr);
            return h;
        }
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINTR && err != WSAEINPROGRESS) {
            fprintf(stderr, "[nio-stage] accept-failed err=%d\n", err);
            fflush(stderr);
            return -1;
        }
        if (!block) return -1;
        if (g_r3_stopping) return -1;
        int tk = vm_block_begin(vm);
        Sleep(10);
        vm_block_end(vm, tk);
    }
}

int nio_selector_register(Vm *vm, int sel_h, int chan_h, int ops, int att_h) {
    Obj *so = heap_get(vm, sel_h);
    if (!so || !so->native_ptr) return -1;
    CsgvSelectorState *ss = (CsgvSelectorState *)so->native_ptr;
    for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
        if (k->channel_h == chan_h) {
            k->ops = ops;
            if (att_h >= 0) k->attachment = att_h;
            k->valid = 1;
            return k->key_h;
        }
    }
    int kh = alloc_fake_instance(vm, "java/nio/channels/SelectionKey");
    if (kh < 0) return -1;
    CsgvNioKeyState *k = (CsgvNioKeyState *)calloc(1, sizeof(CsgvNioKeyState));
    if (!k) return -1;
    k->key_h = kh;
    k->selector_h = sel_h;
    k->channel_h = chan_h;
    k->ops = ops;
    k->attachment = att_h;
    k->valid = 1;
    Obj *ko = heap_get(vm, kh);
    if (ko) ko->native_ptr = k;
    k->next = ss->keys;
    ss->keys = k;
    fprintf(stderr, "[nio-stage] register selector=%d channel=%d ops=%d key=%d\n", sel_h, chan_h, ops, kh);
    fflush(stderr);
    return kh;
}

CsgvNioKeyState *nio_key_state(Vm *vm, int key_h) {
    Obj *o = heap_get(vm, key_h);
    if (!o || o->kind != OBJ_INSTANCE || !o->native_ptr) return NULL;
    return (CsgvNioKeyState *)o->native_ptr;
}

CsgvSelectorState *nio_selector_state(Vm *vm, int sel_h) {
    Obj *o = heap_get(vm, sel_h);
    if (!o || o->kind != OBJ_INSTANCE || !o->native_ptr) return NULL;
    return (CsgvSelectorState *)o->native_ptr;
}

CsgvNioKeyState *nio_find_key_for(Vm *vm, int sel_h, int chan_h) {
    CsgvSelectorState *ss = nio_selector_state(vm, sel_h);
    if (!ss) return NULL;
    for (CsgvNioKeyState *k = ss->keys; k; k = k->next)
        if (k->channel_h == chan_h) return k;
    return NULL;
}

int nio_selector_select(Vm *vm, int sel_h, long timeout_ms, int is_now) {
    CsgvSelectorState *ss = nio_selector_state(vm, sel_h);
    if (!ss) return 0;
    uint64_t deadline = GetTickCount64() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
    int total = 0;
    for (;;) {
        total = 0;
        for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
            k->ready = 0;
            if (!k->valid) continue;
            SOCKET s;
            if (!nio_obj_valid_fd(vm, k->channel_h, &s)) { k->valid = 0; continue; }
            fd_set rfds, wfds;
            FD_ZERO(&rfds); FD_ZERO(&wfds);
            int want_r = (k->ops & (1 | 16)) != 0;
            int want_w = (k->ops & 4) != 0;
            if (!want_r && !want_w) continue;
            if (want_r) FD_SET(s, &rfds);
            if (want_w) FD_SET(s, &wfds);
            TIMEVAL tv;
            tv.tv_sec = 0; tv.tv_usec = 0;
            int r = select(0, want_r ? &rfds : NULL, want_w ? &wfds : NULL, NULL, &tv);
            if (r > 0) {
                if (want_r && FD_ISSET(s, &rfds))
                    k->ready |= (k->ops & 16) ? 16 : 1;
                if (want_w && FD_ISSET(s, &wfds))
                    k->ready |= 4;
                if (k->ready) {
                    total++;
                    if (!k->reported) {
                        k->reported = 1;
                        fprintf(stderr, "[nio-stage] select-ready key=%d channel=%d ready=%d\n", k->key_h, k->channel_h, k->ready);
                        fflush(stderr);
                    }
                }
            }
        }
        if (total > 0 || is_now || timeout_ms <= 0 || GetTickCount64() >= deadline) break;
        if (g_r3_stopping) break;
        int tk = vm_block_begin(vm);
        Sleep(5);
        vm_block_end(vm, tk);
    }
    return total;
}

int nio_make_key_set(Vm *vm, int sel_h, int selected_only) {
    CsgvSelectorState *ss = nio_selector_state(vm, sel_h);
    int n = 0;
    if (ss) {
        for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
            if (!k->valid) continue;
            if (selected_only && k->ready == 0) continue;
            n++;
        }
    }
    int h = heap_alloc(vm, OBJ_NIO_KEY_SET);
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    o->length = n;
    o->native_fd = selected_only;
    if (n > 0) {
        o->ints = (int32_t *)malloc((size_t)n * sizeof(int32_t));
        if (!o->ints) return -1;
        int i = 0;
        for (CsgvNioKeyState *k = ss->keys; k; k = k->next) {
            if (!k->valid) continue;
            if (selected_only && k->ready == 0) continue;
            o->ints[i++] = k->key_h;
        }
    }
    return h;
}

int nio_make_key_iter(Vm *vm, int set_h) {
    Obj *so = heap_get(vm, set_h);
    int n = (so && so->kind == OBJ_NIO_KEY_SET) ? so->length : 0;
    int h = heap_alloc(vm, OBJ_NIO_ITER);
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    o->length = n;
    o->native_fd = 0;
    o->native_aux = -1;
    if (n > 0) {
        o->ints = (int32_t *)malloc((size_t)n * sizeof(int32_t));
        if (!o->ints) return -1;
        memcpy(o->ints, so->ints, (size_t)n * sizeof(int32_t));
    }
    return h;
}
#endif

#if defined(_WIN32) || defined(__CYGWIN__)
static int nio_bb_int_field(Vm *vm, Obj *bo, const char *fld, int *out) {
    Value v = obj_field_value_any(vm, bo, fld);
    if (v.kind == VAL_INT) { *out = v.data; return 0; }
    if (v.kind == VAL_LONG) { *out = (int)v.ldata; return 0; }
    return -1;
}

static int nio_bb_set_int_field(Vm *vm, Obj *bo, const char *fld, int val) {
    if (!bo || bo->kind != OBJ_INSTANCE || !bo->inst_class || !bo->slots || !vm->loader) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, bo->inst_class, fld, &decl, &fi) != 0) return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= bo->slot_count) return -1;
    Value v = v_int(val);
    value_to_slot(&bo->slots[si], &v);
    return 0;
}

int nio_set_ref_field(Vm *vm, Obj *o, const char *fld, int ref_h) {
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class || !o->slots || !vm->loader) return -1;
    LoadedClass *decl = NULL; int fi = -1;
    if (field_find_chain(vm, o->inst_class, fld, &decl, &fi) != 0) return -1;
    int si = instance_base(vm, decl) + instance_slot_index(&decl->cf, fi);
    if (si < 0 || si >= o->slot_count) return -1;
    Value v = (ref_h >= 0) ? v_ref(ref_h) : v_null();
    value_to_slot(&o->slots[si], &v);
    return 0;
}

int nio_bb_view(Vm *vm, int buf_h, NioByteView *bv) {
    memset(bv, 0, sizeof(*bv));
    Obj *bo = heap_get(vm, buf_h);
    if (!bo || bo->kind != OBJ_INSTANCE) return -1;
    if (nio_bb_int_field(vm, bo, "position", &bv->pos) != 0) return -1;
    if (nio_bb_int_field(vm, bo, "limit", &bv->lim) != 0) return -1;
    if (nio_bb_int_field(vm, bo, "offset", &bv->off) != 0) bv->off = 0;
    if (bv->pos < 0) bv->pos = 0;
    if (bv->lim < bv->pos) bv->lim = bv->pos;

    Value hb = obj_field_value_any(vm, bo, "hb");
    if (hb.kind == VAL_REF) {
        Obj *arr = heap_get(vm, hb.data);
        if (!arr || arr->kind != OBJ_BYTE_ARRAY || !arr->ints) return -1;
        bv->is_array = 1;
        bv->arr = arr;
        bv->hb_handle = hb.data;
        return 0;
    }
    Value av = obj_field_value_any(vm, bo, "address");
    long long addr = (av.kind == VAL_LONG) ? av.ldata : (av.kind == VAL_INT ? av.data : 0);
    if (!addr) return -1;
    bv->is_array = 0;
    bv->raw = (char *)(intptr_t)addr;
    return 0;
}

int nio_bb_commit_pos(Vm *vm, int buf_h, int pos) {
    Obj *bo = heap_get(vm, buf_h);
    if (!bo) return -1;
    return nio_bb_set_int_field(vm, bo, "position", pos);
}

int nio_socket_read_bb(Vm *vm, int ch_h, int buf_h) {
    SOCKET s;
    if (!nio_obj_valid_fd(vm, ch_h, &s)) return -1;
    NioByteView bv;
    if (nio_bb_view(vm, buf_h, &bv) != 0) {
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read-bb-view-failed ch=%d buf=%d\n", ch_h, buf_h); fflush(stderr); }
        return 0;
    }
    int want = bv.lim - bv.pos;
    if (want <= 0) return 0;

    /* 不依赖 FIONBIO：先 select 零超时判断可读，可读后 recv 立即返回可用数据。 */
    fd_set rfds; FD_ZERO(&rfds); FD_SET(s, &rfds);
    TIMEVAL tv; tv.tv_sec = 0; tv.tv_usec = 0;
    int sr = select(0, &rfds, NULL, NULL, &tv);
    if (sr <= 0) return 0;

    int got = 0;
    int tmpcap = 65536;
    if (want < tmpcap) tmpcap = want;
    if (bv.is_array) {
        char *tmp = (char *)malloc((size_t)tmpcap);
        if (!tmp) return -1;
        got = recv(s, tmp, tmpcap, 0);
        if (got > 0) {
            for (int i = 0; i < got; i++) {
                int ix = bv.off + bv.pos + i;
                if (ix >= 0 && ix < bv.arr->length) bv.arr->ints[ix] = (unsigned char)tmp[i];
            }
        }
        free(tmp);
    } else {
        got = recv(s, bv.raw + bv.pos, tmpcap, 0);
    }
    if (got > 0) {
        nio_bb_commit_pos(vm, buf_h, bv.pos + got);
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read ch=%d n=%d pos=%d/%d\n", ch_h, got, bv.pos + got, bv.lim); fflush(stderr); }
        return got;
    }
    if (got == 0) {
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read-eof ch=%d\n", ch_h); fflush(stderr); }
        return -1;
    }
    int err = WSAGetLastError();
    if (err == WSAEWOULDBLOCK) return 0;
    if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] read-error ch=%d err=%d\n", ch_h, err); fflush(stderr); }
    return -1;
}

int nio_socket_write_bb(Vm *vm, int ch_h, int buf_h) {
    SOCKET s;
    if (!nio_obj_valid_fd(vm, ch_h, &s)) return -1;
    NioByteView bv;
    if (nio_bb_view(vm, buf_h, &bv) != 0) {
        if (getenv("CSG_DEBUG_NIO")) {
            Obj *_bo = heap_get(vm, buf_h);
            fprintf(stderr, "[nio-stage] write-bb-view-failed ch=%d buf=%d cls=%s\n", ch_h, buf_h,
                    (_bo && _bo->inst_class && _bo->inst_class->name) ? _bo->inst_class->name : "?");
            fflush(stderr);
        }
        return 0;
    }
    int n = bv.lim - bv.pos;
    if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] write-enter ch=%d n=%d\n", ch_h, n); fflush(stderr); }
    if (n <= 0) return 0;
    if (n > 65536) n = 65536;

    fd_set wfds; FD_ZERO(&wfds); FD_SET(s, &wfds);
    TIMEVAL tv; tv.tv_sec = 0; tv.tv_usec = 0;
    int sr = select(0, NULL, &wfds, NULL, &tv);
    if (sr <= 0) return 0;

    int sent = 0;
    if (bv.is_array) {
        char *tmp = (char *)malloc((size_t)n);
        if (!tmp) return -1;
        for (int i = 0; i < n; i++) {
            int ix = bv.off + bv.pos + i;
            tmp[i] = (ix >= 0 && ix < bv.arr->length) ? (char)(bv.arr->ints[ix] & 0xff) : 0;
        }
        sent = send(s, tmp, n, 0);
        free(tmp);
    } else {
        sent = send(s, bv.raw + bv.pos, n, 0);
    }
    if (sent > 0) {
        if (getenv("CSG_DEBUG_NIO")) {
            char _pre[97];
            int _k = sent < 96 ? sent : 96;
            int _arrid = bv.hb_handle;
            int _nz = 0; int _firstix = -1;
            if (bv.is_array && bv.arr && bv.arr->ints) {
                for (int _q = 0; _q < bv.arr->length; _q++) {
                    unsigned char _c = (unsigned char)(bv.arr->ints[_q] & 0xff);
                    if (_c) { _nz++; if (_firstix < 0) _firstix = _q; }
                }
            }
            if (bv.is_array) {
                for (int i = 0; i < _k; i++) {
                    int ix = bv.off + bv.pos + i;
                    unsigned char c = (ix >= 0 && ix < bv.arr->length) ? (unsigned char)(bv.arr->ints[ix] & 0xff) : 0;
                    _pre[i] = (c >= 32 && c < 127) ? (char)c : '.';
                }
            } else {
                for (int i = 0; i < _k; i++) { unsigned char c = (unsigned char)bv.raw[bv.pos + i]; _pre[i] = (c >= 32 && c < 127) ? (char)c : '.'; }
            }
            _pre[_k] = 0;
            fprintf(stderr, "[nio-stage] write ch=%d n=%d array=%d arrid=%d arrlen=%d nz=%d firstix=%d raw=%p pos=%d lim=%d off=%d preview=%s\n", ch_h, sent, bv.is_array, _arrid, bv.arr ? bv.arr->length : -1, _nz, _firstix, (void*)bv.raw, bv.pos, bv.lim, bv.off, _pre);
            fflush(stderr);
        }
        nio_bb_commit_pos(vm, buf_h, bv.pos + sent);
        return sent;
    }
    if (sent < 0) {
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) return 0;
        if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-stage] write-error ch=%d err=%d\n", ch_h, err); fflush(stderr); }
        return -1;
    }
    return 0;
}

long long nio_socket_read_bb_array(Vm *vm, int ch_h, int arr_h, int start, int len) {
    Obj *ao = heap_get(vm, arr_h);
    if (!ao || !obj_is_ref_array(ao->kind) || !ao->refs) return -1;
    if (start < 0) start = 0;
    if (len < 0) len = ao->length - start;
    if (start + len > ao->length) len = ao->length - start;
    long long total = 0;
    for (int i = start; i < start + len; i++) {
        int bh = ao->refs[i];
        if (bh < 0) continue;
        int r = nio_socket_read_bb(vm, ch_h, bh);
        if (r < 0) return total > 0 ? total : r;
        if (r == 0) break;
        total += r;
    }
    return total;
}

long long nio_socket_write_bb_array(Vm *vm, int ch_h, int arr_h, int start, int len) {
    Obj *ao = heap_get(vm, arr_h);
    if (!ao || !obj_is_ref_array(ao->kind) || !ao->refs) return -1;
    if (start < 0) start = 0;
    if (len < 0) len = ao->length - start;
    if (start + len > ao->length) len = ao->length - start;
    long long total = 0;
    for (int i = start; i < start + len; i++) {
        int bh = ao->refs[i];
        if (bh < 0) continue;
        int r = nio_socket_write_bb(vm, ch_h, bh);
        if (r < 0) return total > 0 ? total : r;
        if (r == 0) break;
        total += r;
    }
    return total;
}
#endif
int g_fake_main_thread = -1;

int fake_main_thread_handle(Vm *vm) {
    if (g_fake_main_thread >= 0 && heap_get(vm, g_fake_main_thread))
        return g_fake_main_thread;
    int th = alloc_fake_instance(vm, "java/lang/Thread");
    if (th < 0) return -1;
    int tg = alloc_fake_instance(vm, "java/lang/ThreadGroup");
    if (tg < 0) return -1;
    Value tgv = v_ref(tg);
    Obj *tgo = NULL; int tsi = -1;
    if (obj_field_access(vm, &tgv, "name", &tgo, &tsi, NULL) == 0) {
        int sh = string_alloc(vm, "main", 4);
        if (sh >= 0) {
            tgo->slots[tsi].kind = VAL_REF;
            tgo->slots[tsi].data = sh;
        }
    }
    if (obj_field_access(vm, &tgv, "maxPriority", &tgo, &tsi, NULL) == 0) {
        tgo->slots[tsi].kind = VAL_INT;
        tgo->slots[tsi].data = 10;
    }
    Value thv = v_ref(th);
    Obj *to = NULL; int si = -1;
    if (obj_field_access(vm, &thv, "group", &to, &si, NULL) == 0) {
        to->slots[si].kind = VAL_REF;
        to->slots[si].data = tg;
    }
    if (obj_field_access(vm, &thv, "name", &to, &si, NULL) == 0) {
        int sh = string_alloc(vm, "main", 4);
        if (sh >= 0) { to->slots[si].kind = VAL_REF; to->slots[si].data = sh; }
    }
    if (obj_field_access(vm, &thv, "priority", &to, &si, NULL) == 0) {
        to->slots[si].kind = VAL_INT; to->slots[si].data = 5;
    }
    if (obj_field_access(vm, &thv, "daemon", &to, &si, NULL) == 0) {
        to->slots[si].kind = VAL_INT; to->slots[si].data = 0;
    }
    g_fake_main_thread = th;
    return th;
}



static int make_inet_address(Vm *vm, const unsigned char *b, int n, int *out_h) {
    const char *cn = (n == 16) ? "java/net/Inet6Address" : "java/net/Inet4Address";
    int h = alloc_fake_instance(vm, cn);
    if (h < 0) return -1;
    Obj *o = heap_get(vm, h);
    if (!o) return -1;
    char abuf[64];
    if (n == 16) {
        int loop = 1;
        for (int i = 0; i < 15; i++) if (b[i] != 0) loop = 0;
        if (b[15] != 1) loop = 0;
        if (loop) snprintf(abuf, sizeof(abuf), "0:0:0:0:0:0:0:1");
        else {
            snprintf(abuf, sizeof(abuf), "%x:%x:%x:%x:%x:%x:%x:%x",
                     (b[0] << 8) | b[1], (b[2] << 8) | b[3],
                     (b[4] << 8) | b[5], (b[6] << 8) | b[7],
                     (b[8] << 8) | b[9], (b[10] << 8) | b[11],
                     (b[12] << 8) | b[13], (b[14] << 8) | b[15]);
        }
        o->native_aux = 0;
    } else {
        unsigned char x[4];
        for (int i = 0; i < 4; i++) x[i] = (i < n) ? b[i] : 0;
        snprintf(abuf, sizeof(abuf), "%u.%u.%u.%u", x[0], x[1], x[2], x[3]);
        o->native_aux = (int)(((uint32_t)x[0] << 24) | ((uint32_t)x[1] << 16) |
                              ((uint32_t)x[2] << 8) | (uint32_t)x[3]);
    }
    o->text = vm_dup_str(abuf);
    o->text_owned = 1;
    *out_h = h;
    return 0;
}

#if defined(_WIN32) || defined(__CYGWIN__)
#define CSG_MAX_SOCK_FDS 1024
static SOCKET g_csg_sock_fds[CSG_MAX_SOCK_FDS];
static int g_csg_sock_fds_ready = 0;


static void csg_sock_fds_init(void) {
    if (g_csg_sock_fds_ready) return;
    for (int i = 0; i < CSG_MAX_SOCK_FDS; i++) g_csg_sock_fds[i] = INVALID_SOCKET;
    g_csg_sock_fds_ready = 1;
}
static int csg_sock_fd_alloc(SOCKET s) {
    csg_sock_fds_init();
    for (int i = 0; i < CSG_MAX_SOCK_FDS; i++) {
        if (g_csg_sock_fds[i] == INVALID_SOCKET) { g_csg_sock_fds[i] = s; return i + 1000; }
    }
    return -1;
}
static SOCKET csg_sock_fd_get(int fd) {
    csg_sock_fds_init();
    int i = fd - 1000;
    if (i < 0 || i >= CSG_MAX_SOCK_FDS) return INVALID_SOCKET;
    return g_csg_sock_fds[i];
}
static void csg_sock_fd_free(int fd) {
    csg_sock_fds_init();
    int i = fd - 1000;
    if (i >= 0 && i < CSG_MAX_SOCK_FDS) g_csg_sock_fds[i] = INVALID_SOCKET;
}
static int csg_fd_field(Vm *vm, Value v) {
    Obj *o = (v.kind == VAL_REF) ? heap_get(vm, v.data) : NULL;
    if (!o || o->kind != OBJ_INSTANCE || !o->inst_class) return -1;
    Value fv = obj_field_value_any(vm, o, "fd");
    return (fv.kind == VAL_INT) ? (int)fv.data : -1;
}
static int csg_inet_fill_sin(Vm *vm, Value av, int port, struct sockaddr_in *sin) {
    (void)vm;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_port = htons((unsigned short)(port & 0xffff));
    uint32_t ip = 0x7f000001u;
    Obj *o = (av.kind == VAL_REF) ? heap_get(vm, av.data) : NULL;
    if (o) {
        if (o->native_aux) ip = (uint32_t)o->native_aux;
        else if (o->text) {
            unsigned int a0 = 127, a1 = 0, a2 = 0, a3 = 1;
            if (sscanf(o->text, "%u.%u.%u.%u", &a0, &a1, &a2, &a3) == 4)
                ip = ((uint32_t)(a0 & 255) << 24) | ((uint32_t)(a1 & 255) << 16) |
                     ((uint32_t)(a2 & 255) << 8) | (uint32_t)(a3 & 255);
        }
    }
    sin->sin_addr.s_addr = htonl(ip);
    return 0;
}
static int csg_throw_io(Vm *vm, const char *cls, uint32_t call_pc) {
    return throw_exception_at(vm, vm_alloc_exception(vm, cls), call_pc);
}

/* PlainSocketImpl / SocketInputStream / SocketOutputStream / sun.nio.ch.Net 原生适配 */
int native_plain_socket(Vm *vm, Frame *f, LoadedClass *decl, const MethodInfo *m,
                               int argc, uint32_t call_pc) {
    const char *owner = decl ? decl->name : NULL;
    const char *name = cf_utf8(&decl->cf, m->name_index);
    const char *desc = cf_utf8(&decl->cf, m->desc_index);
    if (!owner || !name || !desc) return -1;
    int is_static = (strcmp(owner, "sun/nio/ch/Net") == 0) ||
                    (strcmp(owner, "java/net/PlainSocketImpl") == 0);
    if (!is_static && f->sp < argc + 1) return -1;
    if (is_static && f->sp < argc) return -1;
    int recv_off = f->sp - argc - (is_static ? 0 : 1);
    if (recv_off < 0) return -1;
    int total = argc + (is_static ? 0 : 1);
    int base = f->sp - argc;

    if (strcmp(owner, "sun/nio/ch/Net") == 0) {
        if (strcmp(name, "connect0") == 0) {
            /* (ZLjava/io/FileDescriptor;Ljava/net/InetAddress;I)I */
            int fd = csg_fd_field(vm, f->stack[base + 1]);
            Value av = f->stack[base + 2];
            int port = (int)f->stack[base + 3].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s == INVALID_SOCKET) {
                f->sp -= total;
                return csg_throw_io(vm, "java/net/SocketException", call_pc);
            }
            struct sockaddr_in sin;
            csg_inet_fill_sin(vm, av, port, &sin);
            int rr = connect(s, (struct sockaddr *)&sin, sizeof(sin));
            f->sp -= total;
            if (rr != 0) {
                int err = WSAGetLastError();
                const char *cls = (err == WSAETIMEDOUT) ? "java/net/SocketTimeoutException" : "java/net/ConnectException";
                return csg_throw_io(vm, cls, call_pc);
            }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        if (strcmp(name, "socket0") == 0) {
            csg_wsa_ensure(); SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            f->sp -= total;
            if (s == INVALID_SOCKET) return csg_throw_io(vm, "java/net/SocketException", call_pc);
            int fd = csg_sock_fd_alloc(s);
            if (fd < 0) { closesocket(s); return csg_throw_io(vm, "java/net/SocketException", call_pc); }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(fd);
            return 0;
        }
        int rv = 0;
        if (strcmp(name, "isIPv6Available0") == 0 || strcmp(name, "isReusePortAvailable0") == 0 ||
            strcmp(name, "shouldShutdownWriteBeforeClose0") == 0 || strcmp(name, "shouldSetBothIPv4AndIPv6Options0") == 0)
            rv = 0;
        else if (strcmp(name, "isExclusiveBindAvailable") == 0) rv = 0;
        f->sp -= total;
        const char *rp = strchr(desc, ')');
        if (rp && rp[1] != 'V') {
            if (rp[1] == 'Z' || rp[1] == 'I') {
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_int(rv);
            }
        }
        return 0;
    }

    if (strcmp(owner, "java/net/PlainSocketImpl") == 0) {
        if (strcmp(name, "initIDs") == 0 || strcmp(name, "waitForConnect") == 0 ||
            strcmp(name, "waitForNewConnection") == 0 || strcmp(name, "configureBlocking") == 0 ||
            strcmp(name, "localAddress") == 0 || strcmp(name, "listen0") == 0 ||
            strcmp(name, "setIntOption") == 0 || strcmp(name, "setSoTimeout0") == 0 ||
            strcmp(name, "sendOOB") == 0 || strcmp(name, "bind0") == 0) {
            f->sp -= total;
            return 0;
        }
        if (strcmp(name, "socket0") == 0) {
            csg_wsa_ensure(); SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            f->sp -= total;
            if (s == INVALID_SOCKET) return csg_throw_io(vm, "java/net/SocketException", call_pc);
            int fd = csg_sock_fd_alloc(s);
            if (fd < 0) { closesocket(s); return csg_throw_io(vm, "java/net/SocketException", call_pc); }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(fd);
            return 0;
        }
        if (strcmp(name, "connect0") == 0) {
            int fd = (int)f->stack[base].data;
            Value av = f->stack[base + 1];
            int port = (int)f->stack[base + 2].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s == INVALID_SOCKET) {
                f->sp -= total;
                return csg_throw_io(vm, "java/net/SocketException", call_pc);
            }
            struct sockaddr_in sin;
            csg_inet_fill_sin(vm, av, port, &sin);
            int rr = connect(s, (struct sockaddr *)&sin, sizeof(sin));
            f->sp -= total;
            if (rr != 0) {
                int err = WSAGetLastError();
                const char *cls = (err == WSAETIMEDOUT) ? "java/net/SocketTimeoutException" : "java/net/ConnectException";
                return csg_throw_io(vm, cls, call_pc);
            }
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        if (strcmp(name, "localPort0") == 0) {
            int fd = (int)f->stack[base].data;
            SOCKET s = csg_sock_fd_get(fd);
            int port = 0;
            if (s != INVALID_SOCKET) {
                struct sockaddr_in sin; int sl = sizeof(sin);
                if (getsockname(s, (struct sockaddr *)&sin, &sl) == 0) port = ntohs(sin.sin_port);
            }
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(port);
            return 0;
        }
        if (strcmp(name, "available0") == 0) {
            int fd = (int)f->stack[base].data;
            SOCKET s = csg_sock_fd_get(fd);
            u_long avail = 0;
            if (s != INVALID_SOCKET) avail = 0;
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int((int)avail);
            return 0;
        }
        if (strcmp(name, "getIntOption") == 0) {
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        if (strcmp(name, "close0") == 0) {
            int fd = (int)f->stack[base].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s != INVALID_SOCKET) { closesocket(s); csg_sock_fd_free(fd); }
            f->sp -= total;
            return 0;
        }
        if (strcmp(name, "shutdown0") == 0) {
            int fd = (int)f->stack[base].data;
            int how = (int)f->stack[base + 1].data;
            SOCKET s = csg_sock_fd_get(fd);
            if (s != INVALID_SOCKET) shutdown(s, how == 2 ? SD_BOTH : SD_SEND);
            f->sp -= total;
            return 0;
        }
        if (strcmp(name, "accept0") == 0) {
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(-1);
            return 0;
        }
        return 0;
    }

    if (strcmp(owner, "java/net/SocketInputStream") == 0 && strcmp(name, "socketRead0") == 0) {
        /* instance: (FileDescriptor, byte[], int, int, int)I */
        int fd = csg_fd_field(vm, f->stack[base]);
        Value bv = f->stack[base + 1];
        int off = (int)f->stack[base + 2].data;
        int len = (int)f->stack[base + 3].data;
        int timeout = (int)f->stack[base + 4].data;
        SOCKET s = csg_sock_fd_get(fd);
        Obj *ao = (bv.kind == VAL_REF) ? heap_get(vm, bv.data) : NULL;
        if (s == INVALID_SOCKET || !ao || ao->kind != OBJ_BYTE_ARRAY || !ao->ints) {
            f->sp -= total;
            return csg_throw_io(vm, "java/net/SocketException", call_pc);
        }
        if (timeout > 0) {
            DWORD tv = (DWORD)timeout;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
        }
        if (len <= 0) {
            f->sp -= total;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(0);
            return 0;
        }
        char *tmp = (char *)malloc((size_t)len);
        if (!tmp) { f->sp -= total; return -1; }
        int r = recv(s, tmp, len, 0);
        if (r > 0) {
            for (int i = 0; i < r; i++) ao->ints[off + i] = (int)(unsigned char)tmp[i];
        }
        free(tmp);
        f->sp -= total;
        if (r < 0) {
            int err = WSAGetLastError();
            if (err == WSAETIMEDOUT) return csg_throw_io(vm, "java/net/SocketTimeoutException", call_pc);
            return csg_throw_io(vm, "java/net/SocketException", call_pc);
        }
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(r == 0 ? -1 : r);
        return 0;
    }

    if (strcmp(owner, "java/net/SocketOutputStream") == 0 && strcmp(name, "socketWrite0") == 0) {
        /* instance: (FileDescriptor, byte[], int, int)V */
        int fd = csg_fd_field(vm, f->stack[base]);
        Value bv = f->stack[base + 1];
        int off = (int)f->stack[base + 2].data;
        int len = (int)f->stack[base + 3].data;
        SOCKET s = csg_sock_fd_get(fd);
        Obj *ao = (bv.kind == VAL_REF) ? heap_get(vm, bv.data) : NULL;
        if (s == INVALID_SOCKET || !ao || ao->kind != OBJ_BYTE_ARRAY || !ao->ints) {
            f->sp -= total;
            return csg_throw_io(vm, "java/net/SocketException", call_pc);
        }
        char *tmp = (char *)malloc((size_t)(len > 0 ? len : 1));
        if (!tmp) { f->sp -= total; return -1; }
        for (int i = 0; i < len; i++) tmp[i] = (char)(ao->ints[off + i] & 0xff);
        int sent = 0;
        while (sent < len) {
            int w = send(s, tmp + sent, len - sent, 0);
            if (w <= 0) break;
            sent += w;
        }
        free(tmp);
        f->sp -= total;
        if (sent < len) return csg_throw_io(vm, "java/net/SocketException", call_pc);
        return 0;
    }
    return 0;
}
#endif
int inet_invoke_try(Vm *vm, Frame *f, const char *owner, const char *name,
                           const char *desc, int argc, int has_recv) {
    if (!owner) return 0;
    if (strncmp(owner, "java/net/Inet", 13) != 0) {
        if (!has_recv || strcmp(owner, "java/lang/Object") != 0 || f->sp < argc + 1) return 0;
        Value _rv0 = f->stack[f->sp - 1 - argc];
        Obj *_ro0 = (_rv0.kind == VAL_REF) ? heap_get(vm, _rv0.data) : NULL;
        if (!_ro0 || !_ro0->inst_class || !_ro0->inst_class->name ||
            strncmp(_ro0->inst_class->name, "java/net/Inet", 13) != 0) return 0;
    }
    if (!has_recv) {
        if (strcmp(owner, "java/net/InetSocketAddress") == 0) {
            if (strcmp(name, "createUnresolved") == 0 && argc == 2) {
                Value hv = f->stack[f->sp - 2];
                Value pv = f->stack[f->sp - 1];
                const char *hs = (hv.kind == VAL_REF) ? value_as_string(vm, &hv) : NULL;
                int h = alloc_fake_instance(vm, "java/net/InetSocketAddress");
                if (h < 0) return -1;
                Obj *o = heap_get(vm, h);
                if (o) {
                    o->text = vm_dup_str(hs ? hs : "");
                    o->text_owned = 1;
                    o->native_aux = (int)pv.data;
                    o->native_fd = (int)pv.data;
                    o->native_handle = -1;
                    o->length = 1;
                }
                f->sp -= 2;
                if (f->sp >= f->stack_cap) return -1;
                f->stack[f->sp++] = v_ref(h);
                return 1;
            }
            return 0;
        }
        if (strcmp(owner, "java/net/InetAddress") != 0) return 0;
        int handled = 0;
        int out_h = -1;
        if (strcmp(name, "getLocalHost") == 0 ||
            strcmp(name, "getLoopbackAddress") == 0) {
            unsigned char b[16] = {127, 0, 0, 1};
            if (strcmp(desc, "()Ljava/net/Inet6Address;") == 0) {
                memset(b, 0, 16); b[15] = 1;
                if (make_inet_address(vm, b, 16, &out_h) != 0) return -1;
            } else {
                if (make_inet_address(vm, b, 4, &out_h) != 0) return -1;
            }
            handled = 1;
        } else if (strcmp(name, "getByAddress") == 0 || strcmp(name, "getByName") == 0) {
            unsigned char b[16];
            int n = 4;
            int got = 0;
            if (strcmp(name, "getByAddress") == 0) {
                int ai = strstr(desc, "Ljava/lang/String;[B") ? 1 : 0;
                if (f->sp >= argc && argc > ai) {
                    Value bv = f->stack[f->sp - argc + ai];
                    if (bv.kind == VAL_REF) {
                        Obj *bo = heap_get(vm, bv.data);
                        if (bo && bo->kind == OBJ_BYTE_ARRAY && bo->ints && bo->length > 0) {
                            n = (bo->length >= 16) ? 16 : bo->length;
                            for (int i = 0; i < n; i++) b[i] = (unsigned char)(bo->ints[i] & 0xff);
                            got = 1;
                        }
                    }
                }
            } else if (f->sp >= argc && argc >= 1) {
                Value sv = f->stack[f->sp - argc];
                const char *hs = (sv.kind == VAL_REF) ? value_as_string(vm, &sv) : NULL;
                if (hs && strchr(hs, ':')) {
                    memset(b, 0, 16); b[15] = 1; n = 16; got = 1;
                } else {
                    unsigned int a0 = 127, a1 = 0, a2 = 0, a3 = 1;
                    if (hs) sscanf(hs, "%u.%u.%u.%u", &a0, &a1, &a2, &a3);
                    b[0] = (unsigned char)a0; b[1] = (unsigned char)a1;
                    b[2] = (unsigned char)a2; b[3] = (unsigned char)a3;
                    n = 4; got = 1;
                }
            }
            if (got) {
                int want6 = strstr(desc, "Ljava/net/Inet6Address;") != NULL;
                if (want6) { memset(b, 0, 16); b[15] = 1; n = 16; }
                if (make_inet_address(vm, b, n, &out_h) != 0) return -1;
                handled = 1;
            }
        } else if (strcmp(name, "getAllByName") == 0 && argc >= 1) {
            int addr_h = -1;
            unsigned char b[4] = {127, 0, 0, 1};
            if (f->sp >= argc) {
                Value sv = f->stack[f->sp - argc];
                const char *hs = (sv.kind == VAL_REF) ? value_as_string(vm, &sv) : NULL;
                if (hs && hs[0]) {
                    unsigned int a0 = 0, a1 = 0, a2 = 0, a3 = 0;
                    if (sscanf(hs, "%u.%u.%u.%u", &a0, &a1, &a2, &a3) == 4) {
                        b[0] = (unsigned char)a0; b[1] = (unsigned char)a1;
                        b[2] = (unsigned char)a2; b[3] = (unsigned char)a3;
                    }
#if defined(_WIN32) || defined(__CYGWIN__)
                    else {
                        nio_wsa_init();
                        struct hostent *he = gethostbyname(hs);
                        if (he && he->h_addr_list && he->h_addr_list[0])
                            memcpy(b, he->h_addr_list[0], 4);
                    }
#endif
                }
            }
            if (make_inet_address(vm, b, 4, &addr_h) != 0) return -1;
            int ah = reflect_new_array(vm, "java/net/InetAddress", 1);
            if (ah < 0) return -1;
            Obj *ao = heap_get(vm, ah);
            if (ao && ao->refs) ao->refs[0] = addr_h;
            out_h = ah;
            handled = 1;
        }
        if (handled) {
            f->sp -= argc;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (out_h >= 0) ? v_ref(out_h) : v_null();
            return 1;
        }
        return 0;
    }
    if (f->sp < argc + 1) return 0;
    Value recv = f->stack[f->sp - 1 - argc];
    Obj *ro = (recv.kind == VAL_REF) ? heap_get(vm, recv.data) : NULL;
    if (!ro) return 0;
    const char *cn = (ro->inst_class && ro->inst_class->name) ? ro->inst_class->name : "";
    if (strcmp(cn, "java/net/InetSocketAddress") == 0 ||
        strcmp(owner, "java/net/InetSocketAddress") == 0) {
        if (strcmp(name, "isUnresolved") == 0 && argc == 0) {
            int uv = ro->length ? 1 : 0;
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(uv);
            return 1;
        }
        if (strcmp(name, "getPort") == 0 && argc == 0) {
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(ro->native_aux);
            return 1;
        }
        if ((strcmp(name, "getHostString") == 0 || strcmp(name, "getHostName") == 0) && argc == 0) {
            const char *hs = (ro->text && ro->text[0]) ? ro->text : "localhost";
            int sh = heap_new_string(vm, hs, strlen(hs));
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
            return 1;
        }
        if (strcmp(name, "getAddress") == 0 && argc == 0) {
            int ah = -1;
            if (ro->native_handle > 0) {
                ah = (int)ro->native_handle;
            } else if (!ro->length) {
                unsigned char b[16];
                int n = 4;
                const char *hs = (ro->text && ro->text[0]) ? ro->text : "127.0.0.1";
                if (strchr(hs, ':')) {
                    memset(b, 0, 16); b[15] = 1; n = 16;
                } else {
                    unsigned int a0 = 127, a1 = 0, a2 = 0, a3 = 1;
                    sscanf(hs, "%u.%u.%u.%u", &a0, &a1, &a2, &a3);
                    b[0] = (unsigned char)a0; b[1] = (unsigned char)a1;
                    b[2] = (unsigned char)a2; b[3] = (unsigned char)a3;
                }
                if (make_inet_address(vm, b, n, &ah) != 0) return -1;
                ro->native_handle = (intptr_t)ah;
            }
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (ah >= 0) ? v_ref(ah) : v_null();
            return 1;
        }
        if (strcmp(name, "toString") == 0 && argc == 0) {
            const char *hs = (ro->text && ro->text[0]) ? ro->text : "0.0.0.0";
            char tb[160];
            snprintf(tb, sizeof(tb), "%s:%d", hs, ro->native_aux);
            int sh = heap_new_string(vm, tb, strlen(tb));
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
            return 1;
        }
        if (strcmp(name, "hashCode") == 0 && argc == 0) {
            int hv = ro->native_aux ^ (ro->text ? (int)strlen(ro->text) : 0);
            f->sp -= 1;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(hv);
            return 1;
        }
        if (strcmp(name, "equals") == 0 && argc == 1) {
            Value ov = f->stack[f->sp - 1];
            int eq = (ov.kind == VAL_REF && recv.kind == VAL_REF && ov.data == recv.data) ? 1 : 0;
            if (!eq && ov.kind == VAL_REF) {
                Obj *oo = heap_get(vm, ov.data);
                if (oo && oo->native_aux == ro->native_aux && oo->text && ro->text &&
                    strcmp(oo->text, ro->text) == 0) eq = 1;
            }
            f->sp -= 2;
            if (f->sp >= f->stack_cap) return -1;
            f->stack[f->sp++] = v_int(eq);
            return 1;
        }
        return 0;
    }
    if (strcmp(name, "getHostAddress") == 0 && argc == 0) {
        const char *hs = (ro->text && ro->text[0]) ? ro->text : "127.0.0.1";
        int sh = heap_new_string(vm, hs, strlen(hs));
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
        return 1;
    }
    if ((strcmp(name, "getHostName") == 0 || strcmp(name, "getCanonicalHostName") == 0) && argc == 0) {
        const char *hs = "localhost";
        int sh = heap_new_string(vm, hs, strlen(hs));
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
        return 1;
    }
    if (strcmp(name, "toString") == 0 && argc == 0) {
        const char *hs = (ro->text && ro->text[0]) ? ro->text : "127.0.0.1";
        char tb[128];
        snprintf(tb, sizeof(tb), "localhost/%s", hs);
        int sh = heap_new_string(vm, tb, strlen(tb));
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = (sh >= 0) ? v_ref(sh) : v_null();
        return 1;
    }
    if ((strcmp(name, "isLinkLocalAddress") == 0 || strcmp(name, "isSiteLocalAddress") == 0 ||
         strcmp(name, "isMCOrgLocal") == 0 || strcmp(name, "isMCSiteLocal") == 0 ||
         strcmp(name, "isMCLinkLocal") == 0 || strcmp(name, "isMCNodeLocal") == 0 ||
         strcmp(name, "isMCGlobal") == 0) && argc == 0) {
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(0);
        return 1;
    }
    if (strcmp(name, "isLoopbackAddress") == 0 && argc == 0) {
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(1);
        return 1;
    }
    if ((strcmp(name, "isAnyLocalAddress") == 0 || strcmp(name, "isMulticastAddress") == 0) && argc == 0) {
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(0);
        return 1;
    }
    if (strcmp(name, "hashCode") == 0 && argc == 0) {
        int hv = ro->native_aux;
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(hv);
        return 1;
    }
    if (strcmp(name, "equals") == 0 && argc == 1) {
        Value ov = f->stack[f->sp - 1];
        int eq = (ov.kind == VAL_REF && recv.kind == VAL_REF && ov.data == recv.data) ? 1 : 0;
        if (!eq && ov.kind == VAL_REF) {
            Obj *oo = heap_get(vm, ov.data);
            if (oo && oo->text && ro->text && strcmp(oo->text, ro->text) == 0) eq = 1;
        }
        f->sp -= 2;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_int(eq);
        return 1;
    }
    if (strcmp(name, "getAddress") == 0 && argc == 0) {
        int is6 = strstr(cn, "Inet6") != NULL;
        int n = is6 ? 16 : 4;
        int bh = reflect_new_array(vm, "byte", n);
        if (bh < 0) return -1;
        Obj *bo = heap_get(vm, bh);
        if (bo && bo->ints) {
            if (is6) { for (int i = 0; i < 16; i++) bo->ints[i] = 0; bo->ints[15] = 1; }
            else {
                uint32_t pa = (uint32_t)ro->native_aux;
                for (int i = 0; i < 4; i++) bo->ints[i] = (int)((pa >> (24 - 8 * i)) & 0xff);
            }
        }
        f->sp -= 1;
        if (f->sp >= f->stack_cap) return -1;
        f->stack[f->sp++] = v_ref(bh);
        return 1;
    }
    return 0;
}

#if defined(_WIN32) || defined(__CYGWIN__)
/* ===== 可运行线程调度：主线程/工作线程入口、Thread.start/join ===== */
Value obj_field_value_any(Vm *vm, Obj *o, const char *name);
int fake_main_thread_handle(Vm *vm);
/* g_threads 在前方声明，供 watchdog 输出线程栈 */
static int g_sched_main_ready = 0;

void csgv_sched_begin_main(Vm *vm) {
    if (g_sched_main_ready) return;
    vm_sched_init_cs();
    CsgvThreadState *ts = (CsgvThreadState *)calloc(1, sizeof(*ts));
    if (!ts) return;
    ts->vm = vm;
    ts->thread_obj = -1;
    ts->is_main = 1;
    ts->alive = 1;
    ts->last_exc_handler_idx = -1;
    ts->last_yield_tick = GetTickCount();
    ts->next = g_threads;
    g_threads = ts;
    csgv_tls_set(ts);
    vm_lock_acquire(vm);
    g_sched_main_ready = 1;
}
CsgvThreadState *csgv_find_thread_state(int thread_obj) {
    for (CsgvThreadState *ts = g_threads; ts; ts = ts->next)
        if (ts->thread_obj == thread_obj) return ts;
    return NULL;
}
int csgv_thread_is_alive(int thread_obj) {
    CsgvThreadState *ts = csgv_find_thread_state(thread_obj);
    if (!ts) return 0;
    return ts->alive;
}
int csgv_thread_join_obj(Vm *vm, int thread_obj, long timeout_ms) {
    CsgvThreadState *ts = csgv_find_thread_state(thread_obj);
    if (!ts || !ts->os_thread) return 0;
    int token = vm_block_begin(vm);
    DWORD w = WaitForSingleObject(ts->os_thread, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
    vm_block_end(vm, token);
    return w == WAIT_OBJECT_0 ? 0 : 1;
}
int csgv_current_thread_obj(Vm *vm) {
    CsgvThreadState *ts = csgv_tls_get();
    if (getenv("CSG_DEBUG_THREAD")) fprintf(stderr, "[curthr] tid=%lu ts=%p obj=%d heap=%d exists=%d\n", (unsigned long)GetCurrentThreadId(), (void*)ts, ts ? ts->thread_obj : -99, vm->heap_count, (ts && ts->thread_obj >= 0) ? (heap_get(vm, ts->thread_obj) != NULL) : -1);
    if (ts && ts->vm == vm && ts->thread_obj >= 0)
        return ts->thread_obj;
    return fake_main_thread_handle(vm);
}
static unsigned long __stdcall csgv_java_thread_entry(void *arg) {
    CsgvThreadState *ts = (CsgvThreadState *)arg;
    if (!ts || !ts->vm) return 0;
    Vm *vm = ts->vm;
    csgv_tls_set(ts);
    vm_lock_acquire(vm);
    if (getenv("CSG_DEBUG_NIO")) { Obj *_to=heap_get(vm,ts->target_obj); fprintf(stderr, "[nio-thread] enter obj=%d target=%d cls=%s\n", ts->thread_obj, ts->target_obj, (_to && _to->inst_class && _to->inst_class->name)?_to->inst_class->name:"?"); fflush(stderr); }
    vm->frame_count = 0;
    Obj *to = heap_get(vm, ts->target_obj);
    if (to) {
        LoadedClass *lc = to->inst_class;
        if (lc && ensure_initialized(vm, lc) == 0) {
            const MethodInfo *m = NULL;
            LoadedClass *decl = method_owner_cached(vm, lc, "run", "()V", &m);
            if (decl && m && !(m->access_flags & ACC_ABSTRACT)) {
                Frame dummy; memset(&dummy, 0, sizeof(dummy));
                MethodInfo dm; memset(&dm, 0, sizeof(dm));
                dm.max_stack = 64; dm.max_locals = 16;
                if (frame_alloc_slots(&dummy, &dm) == 0) {
                    dummy.sync_handle = -1;
                    vm->frames[0] = dummy;
                    vm->frame_count = 1;
                    Value ret; memset(&ret, 0, sizeof(ret));
                    invoke_method_sync(vm, decl, m, ts->target_obj, NULL, 0, &ret);
                    for (int i = vm->frame_count - 1; i >= 1; i--) frame_release(&vm->frames[i]);
                    vm->frame_count = 0;
                    frame_release(&dummy);
                }
            }
        }
    }
    if (getenv("CSG_DEBUG_NIO")) { fprintf(stderr, "[nio-thread] exit obj=%d\n", ts->thread_obj); fflush(stderr); }
    ts->alive = 0;
    vm->frame_count = 0;
    vm_lock_release(vm);
    return 0;
}
int csgv_spawn_java_thread(Vm *vm, int thread_obj) {
    if (getenv("CSG_DEBUG_NIO")) { Obj *_to = heap_get(vm, thread_obj); fprintf(stderr, "[nio-thread] spawn obj=%d cls=%s\n", thread_obj, (_to && _to->inst_class && _to->inst_class->name)?_to->inst_class->name:"?"); fflush(stderr); }
    CsgvThreadState *cur = csgv_tls_get();
    if (!cur || cur->vm != vm) return -1;
    if (csgv_find_thread_state(thread_obj)) return 0; /* 已启动 */
    Obj *to = heap_get(vm, thread_obj);
    if (!to) return -1;
    int target_obj = thread_obj;
    Value tv = obj_field_value_any(vm, to, "target");
    if (tv.kind == VAL_REF && heap_get(vm, tv.data)) target_obj = tv.data;
    {
        Obj *tgo = heap_get(vm, target_obj);
        if (tgo && tgo->inst_class && tgo->inst_class->name &&
            strcmp(tgo->inst_class->name, "sun/java2d/Disposer") == 0) return 0;
    }
    CsgvThreadState *ts = (CsgvThreadState *)calloc(1, sizeof(*ts));
    if (!ts) return -1;
    ts->vm = vm;
    ts->thread_obj = thread_obj;
    ts->target_obj = target_obj;
    ts->alive = 1;
    ts->last_exc_handler_idx = -1;
    ts->last_yield_tick = GetTickCount();
    ts->frame_count = 0;
    ts->next = g_threads;
    g_threads = ts;
    ts->os_thread = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)csgv_java_thread_entry, ts, 0, NULL);
    if (!ts->os_thread) { ts->alive = 0; return -1; }
    /* 新线程在全局 VM 锁上等待；主线程进入阻塞点或 HTTP 等待时自然获得调度 */
    return 0;
}

int csgv_stop_java_threads(Vm *vm) {
    if (!vm) return 0;
    vm->stopping = 1;
    if (!g_sched_main_ready) return 0;
    for (CsgvThreadState *ts = g_threads; ts; ts = ts->next) {
        if (!ts->is_main) ts->stop_requested = 1;
    }
    /* 主线程退出时必须先释放 VM 锁，让后台线程有机会观察到 stopping 并
       从阻塞点返回；否则直接 heap_release 后它们仍会访问已释放对象。 */
    vm_lock_release(vm);
    DWORD deadline = GetTickCount() + 1500;
    for (;;) {
        int any_alive = 0;
        for (CsgvThreadState *ts = g_threads; ts; ts = ts->next) {
            if (!ts->is_main && ts->alive) { any_alive = 1; break; }
        }
        if (!any_alive) break;
        if ((int32_t)(GetTickCount() - deadline) >= 0) break;
        Sleep(10);
    }
    int remaining = 0;
    for (CsgvThreadState *ts = g_threads; ts; ts = ts->next) {
        if (ts->is_main) continue;
        if (ts->alive && ts->os_thread) {
            remaining++;
        } else if (ts->os_thread) {
            /* 已自行退出的线程安全关闭句柄，防止句柄泄漏。 */
            CloseHandle(ts->os_thread);
            ts->os_thread = NULL;
        }
    }
    return remaining;
}

/* ===== R3 真实请求分发：扫描应用类注解构建路由，并用 VM 执行控制器方法 ===== */
typedef struct {
    char method[8];
    char path[256];
    char cls[256];
    char mname[64];
    char mdesc[256];
} R3Route;
static R3Route g_r3_routes[64];
int g_r3_route_count = 0;
static int g_r3_routes_built = 0;

static int r3_ann_find_str(Vm *vm, Obj *ao, const char *key, char *out, size_t cap) {
    if (!ao || ao->kind != OBJ_ANNOTATION || !ao->anno) return -1;
    ObjAnno *an = ao->anno;
    for (int i = 0; i < an->n; i++) {
        if (!an->keys || !an->keys[i] || strcmp(an->keys[i], key) != 0) continue;
        uint8_t tag = an->tags ? an->tags[i] : 0;
        int ref = an->refs ? an->refs[i] : -1;
        Obj *vo = ref >= 0 ? heap_get(vm, ref) : NULL;
        if (tag == 's' && vo) {
            const char *txt = string_text_of(vo);
            if (!txt) txt = string_text_slow(vm, vo);
            if (txt && txt[0]) { snprintf(out, cap, "%s", txt); return 0; }
        } else if (tag == '[' && vo && vo->refs && vo->length > 0) {
            Obj *so = heap_get(vm, vo->refs[0]);
            const char *txt = string_text_of(so);
            if (!txt) txt = string_text_slow(vm, so);
            if (txt && txt[0]) { snprintf(out, cap, "%s", txt); return 0; }
        }
    }
    return -1;
}

static int r3_class_is_controller(Vm *vm, LoadedClass *lc) {
    int ah = build_annotation_array(vm, lc, 0, 0);
    if (ah < 0) return 0;
    Obj *arr = heap_get(vm, ah);
    if (!arr || !arr->refs) return 0;
    for (int i = 0; i < arr->length; i++) {
        Obj *an = heap_get(vm, arr->refs[i]);
        const char *cn = an && an->elem_cls ? an->elem_cls : NULL;
        if (!cn) continue;
        if (strstr(cn, "RestController") || strstr(cn, "Controller")) return 1;
    }
    return 0;
}

static void r3_collect_routes(Vm *vm, LoadedClass *lc) {
    if (!lc || g_r3_route_count >= 64) return;
    for (uint16_t mi = 0; mi < lc->cf.methods_count && g_r3_route_count < 64; mi++) {
        const char *mn = cf_utf8(&lc->cf, lc->cf.methods[mi].name_index);
        const char *md = cf_utf8(&lc->cf, lc->cf.methods[mi].desc_index);
        if (!mn || !md || strcmp(mn, "<init>") == 0) continue;
        int ah = build_annotation_array(vm, lc, 1, (int)mi);
        if (ah < 0) continue;
        Obj *arr = heap_get(vm, ah);
        if (!arr || !arr->refs) continue;
        for (int i = 0; i < arr->length && g_r3_route_count < 64; i++) {
            Obj *an = heap_get(vm, arr->refs[i]);
            const char *cn = an && an->elem_cls ? an->elem_cls : NULL;
            if (!cn) continue;
            const char *hm = NULL;
            if (strstr(cn, "GetMapping")) hm = "GET";
            else if (strstr(cn, "PostMapping")) hm = "POST";
            else if (strstr(cn, "PutMapping")) hm = "PUT";
            else if (strstr(cn, "DeleteMapping")) hm = "DELETE";
            else if (strstr(cn, "PatchMapping")) hm = "PATCH";
            else if (strstr(cn, "RequestMapping")) hm = "GET";
            if (!hm) continue;
            char rp[256] = "";
            if (r3_ann_find_str(vm, an, "value", rp, sizeof(rp)) != 0 &&
                r3_ann_find_str(vm, an, "path", rp, sizeof(rp)) != 0) continue;
            if (!rp[0]) continue;
            R3Route *r = &g_r3_routes[g_r3_route_count++];
            memset(r, 0, sizeof(*r));
            snprintf(r->method, sizeof(r->method), "%s", hm);
            snprintf(r->path, sizeof(r->path), "%s%s", rp[0] == '/' ? "" : "/", rp);
            snprintf(r->cls, sizeof(r->cls), "%s", lc->name ? lc->name : "");
            snprintf(r->mname, sizeof(r->mname), "%s", mn);
            snprintf(r->mdesc, sizeof(r->mdesc), "%s", md);
        }
    }
}

static void r3_scan_dir(Vm *vm, const char *dir, int depth) {
    if (g_r3_route_count >= 64 || depth > 8) return;
#if defined(_WIN32) || defined(__CYGWIN__)
    char pat[1600];
    int pn = snprintf(pat, sizeof(pat), "%s\\*", dir);
    if (pn <= 0 || (size_t)pn >= sizeof(pat)) return;
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileExA(pat, FindExInfoBasic, &fd, FindExSearchNameMatch,
                                NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const char *nm = fd.cFileName;
        if (nm[0] == '.' && (nm[1] == 0 || (nm[1] == '.' && nm[2] == 0))) continue;
        if (g_r3_route_count >= 64) break;
        char full[2048];
        snprintf(full, sizeof(full), "%s/%s", dir, nm);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            r3_scan_dir(vm, full, depth + 1);
        } else {
            size_t n = strlen(nm);
            if (n <= 6 || nm[n - 6] != '.' || nm[n - 5] != 'c' || nm[n - 4] != 'l' ||
                nm[n - 3] != 'a' || nm[n - 2] != 's' || nm[n - 1] != 's') continue;
            LoadedClass *lc = cl_load_file(vm->loader, full);
            if (!lc) continue;
            if (r3_class_is_controller(vm, lc)) r3_collect_routes(vm, lc);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_r3_route_count < 64) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[2048];
        snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            r3_scan_dir(vm, full, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
            size_t n = strlen(de->d_name);
            if (n <= 6 || strcmp(de->d_name + n - 6, ".class") != 0) continue;
            LoadedClass *lc = cl_load_file(vm->loader, full);
            if (!lc) continue;
            if (r3_class_is_controller(vm, lc)) r3_collect_routes(vm, lc);
        }
    }
    closedir(d);
#endif
}

/* J4 过渡开关：默认保留 legacy 注解路由 + C HTTP 线程；CSG_R3_LEGACY=0 关闭过渡路径，
   用于验证/推进真实 Tomcat NIO Connector → Spring MVC DispatcherServlet 链路。 */
int r3_legacy_enabled(void) {
    const char *v = getenv("CSG_R3_LEGACY");
    if (v && strcmp(v, "0") == 0) return 0;
    return 1;
}

void csgv_tomcat_temp_path(char *out, size_t cap, const char *prefix) {
    const char *base = getenv("CSG_TOMCAT_TMPDIR");
    if (!base || !base[0]) base = getenv("TEMP");
    if (!base || !base[0]) base = getenv("TMP");
    if (!base || !base[0]) base = "build\\tmp";
    const char *pfx = (prefix && prefix[0]) ? prefix : "tomcat";
    snprintf(out, cap, "%s\\%s-csgv", base, pfx);
    /* 真建目录，避免后续真实 File/资源路径检查失败；失败时忽略。 */
    DWORD attr = GetFileAttributesA(out);
    if (attr == INVALID_FILE_ATTRIBUTES) CreateDirectoryA(out, NULL);
}

void r3_ensure_routes(Vm *vm) {
    if (g_r3_routes_built) return;
    g_r3_routes_built = 1;
    g_r3_route_count = 0;
    if (!vm || !vm->loader || !vm->classpath) return;
    char cp0[2048];
    const char *cp = vm->classpath;
    const char *semi = strchr(cp, ';');
    size_t len = semi ? (size_t)(semi - cp) : strlen(cp);
    if (len >= sizeof(cp0)) len = sizeof(cp0) - 1;
    memcpy(cp0, cp, len); cp0[len] = 0;
    for (size_t i = 0; cp0[i]; i++) if (cp0[i] == '\\') cp0[i] = '/';
    r3_scan_dir(vm, cp0[0] ? cp0 : ".", 0);
    /* Boot fat jar：classpath 第一项是 jar 而非目录，改扫 BOOT-INF/classes 应用类。 */
    char **boot_classes = NULL; int boot_count = 0;
    if (cp_list_boot_app_classes(vm->classpath, &boot_classes, &boot_count) == 0) {
        if (getenv("CSG_R3_ROUTES")) fprintf(stderr, "[routes] boot_classes=%d\n", boot_count);
        for (int i = 0; i < boot_count && g_r3_route_count < 64; i++) {
            LoadedClass *lc = cl_load(vm->loader, boot_classes[i]);
            if (getenv("CSG_R3_ROUTES")) fprintf(stderr, "[routes] appcls=%s lc=%p ctrl=%d\n", boot_classes[i], (void*)lc, lc ? r3_class_is_controller(vm, lc) : -1);
            if (lc && r3_class_is_controller(vm, lc)) r3_collect_routes(vm, lc);
            free(boot_classes[i]);
        }
        free(boot_classes);
    }
    if (getenv("CSG_R3_ROUTES")) fprintf(stderr, "[routes] count=%d\n", g_r3_route_count);
}

static int r3_dispatch_http(Vm *vm, const char *method, const char *path,
                            char *body, size_t body_cap, int *status) {
    r3_ensure_routes(vm);
    R3Route *hit = NULL;
    for (int i = 0; i < g_r3_route_count; i++) {
        if (strcmp(g_r3_routes[i].method, method) == 0 &&
            strcmp(g_r3_routes[i].path, path) == 0) { hit = &g_r3_routes[i]; break; }
    }
    if (!hit) {
        fprintf(stderr, "[r3-stage] request pipeline=transition-legacy transport=c-http-thread method=%s path=%s result=404\n", method, path);
        fflush(stderr);
        *status = 404;
        snprintf(body, body_cap, "not found");
        return 0;
    }
    fprintf(stderr, "[r3-stage] request pipeline=transition-legacy transport=c-http-thread method=%s path=%s handler=%s#%s\n",
            method, path, hit->cls, hit->mname);
    fflush(stderr);
    LoadedClass *lc = cl_load(vm->loader, hit->cls);
    if (!lc || ensure_initialized(vm, lc) != 0) {
        *status = 500; snprintf(body, body_cap, "controller load failed"); return 0;
    }
    const MethodInfo *m = cf_find_method(&lc->cf, hit->mname, hit->mdesc);
    if (!m || !m->code) {
        *status = 500; snprintf(body, body_cap, "handler not found"); return 0;
    }
    int oh = heap_alloc(vm, OBJ_INSTANCE);
    if (oh < 0) { *status = 500; snprintf(body, body_cap, "out of memory"); return 0; }
    Obj *oo = heap_at(vm, oh);
    oo->inst_class = lc;
    if (init_instance_slots(vm, oo, lc) != 0) { *status = 500; snprintf(body, body_cap, "init failed"); return 0; }

    Frame dummy; memset(&dummy, 0, sizeof(dummy));
    MethodInfo dm; memset(&dm, 0, sizeof(dm));
    dm.max_stack = 16; dm.max_locals = 16;
    if (frame_alloc_slots(&dummy, &dm) != 0) { *status = 500; snprintf(body, body_cap, "frame failed"); return 0; }
    dummy.sync_handle = -1;
    vm->frames[0] = dummy;
    vm->frame_count = 1;
    Value ret; memset(&ret, 0, sizeof(ret));
    int ir = invoke_method_sync(vm, lc, m, oh, NULL, 0, &ret);
    const char *txt = (ir == 0 && ret.kind == VAL_REF) ? value_as_string(vm, &ret) : NULL;
    if (!ir && ret.kind == VAL_REF && !txt) txt = "";
    /* 回收测试调用可能遗留的帧和 dummy */
    for (int i = vm->frame_count - 1; i >= 1; i--) frame_release(&vm->frames[i]);
    vm->frame_count = 0;
    frame_release(&dummy);
    if (ir != 0) {
        *status = 500; snprintf(body, body_cap, "handler execution failed"); return 0;
    }
    *status = 200;
    snprintf(body, body_cap, "%s", txt ? txt : "");
    return 0;
}

void csgv_serve_http_from_vm(Vm *vm) {
    if (!vm || g_r3_http_started == 0) return;
    LONG handled = 0;
    DWORD t0 = GetTickCount();
    int tk = 0;
    while (GetTickCount() - t0 < 15000) {
        LONG seq = g_r3_req_seq;
        if (seq > handled && InterlockedCompareExchange(&g_r3_resp_seq, seq, seq) != seq) {
            if (tk) { vm_block_end(vm, tk); tk = 0; }
            char body[8192]; body[0] = 0;
            int status = 404;
            r3_dispatch_http(vm, g_r3_req_method, g_r3_req_path, body, sizeof(body), &status);
            snprintf(g_r3_resp_body, sizeof(g_r3_resp_body), "%s", body);
            g_r3_resp_status = status;
            handled = seq;
            InterlockedExchange(&g_r3_resp_seq, seq);
            if (status == 200) {
                if (!tk) tk = vm_block_begin(vm);
                for (int i = 0; i < 500 && g_r3_http_served == 0; i++) Sleep(10);
                break;
            }
        } else {
            if (!tk) tk = vm_block_begin(vm);
            Sleep(10);
        }
    }
    if (tk) vm_block_end(vm, tk);
}
#endif
