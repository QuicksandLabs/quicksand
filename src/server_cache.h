#ifndef QS_SERVER_CACHE_H
#define QS_SERVER_CACHE_H

#include "cache.h"
#include "server_workspace.h"
#include <sys/stat.h>

#define SERVER_SEALS (F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE)

typedef struct {
    uint64_t hits, misses;
    size_t bytes;
    unsigned entries, snapshots;
} ServerStats;

typedef struct ServerStore ServerStore;
typedef struct ServerStages ServerStages;

int server_connect(int directory);
bool server_fetch(int socket, Digest key, Digest signature, struct stat *st, Buffer destination);
void server_remember(int socket, Digest key, Digest signature, size_t bytes);
void server_invalidate(int directory);
int server_listen(Cache *cache);
ServerStore *server_store(Cache *cache, Workspace *workspace, ServerStages *stages);
void server_drain(ServerStore *store, int socket);
void server_dispose(ServerStore *store);
ServerStats server_stats(const ServerStore *store);
int cache_directory(const Cache *cache);
int cache_peer(const Cache *cache);
Digest cache_authenticate(Cache *cache, Digest key, Buffer value);
bool cache_verified(Cache *cache, Digest key, Digest expected, Buffer value);
bool cache_read_verified(Cache *cache, Digest key, Digest signature, Buffer destination, struct stat *st);
void server_read_workspace(Workspace *workspace);
ServerStages *server_stages(Cache *cache);
void server_clear_stages(ServerStages *stages);
uint64_t server_epoch(const ServerStages *stages);
unsigned server_stage_count(const ServerStages *stages);
int server_stage_open(void);
void server_stage_enter(ServerStages *stages, int fd);
bool server_stage_writable(void);
void server_stage_commit(ServerStages *stages, int fd, uint64_t epoch);
Buffer server_stage_load(Cache *cache, Digest key);
void server_stage_save(Cache *cache, Digest key, Buffer value);

#endif
