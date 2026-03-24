#include "mgit.h"
#include <arpa/inet.h>
#include <errno.h>

// --- Safe I/O Helpers ---
ssize_t read_all(int fd, void* buf, size_t count)
{
    size_t total = 0;
    while (total < count) {
        ssize_t ret = read(fd, (char*)buf + total, count - total);
        if (ret == 0) break;
        if (ret < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        total += ret;
    }
    return total;
}

ssize_t write_all(int fd, const void* buf, size_t count)
{
    size_t total = 0;
    while (total < count) {
        ssize_t ret = write(fd, (const char*)buf + total, count - total);
        if (ret < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        total += ret;
    }
    return total;
}
// --- Serialization Helper ---
static void* serialize_snapshot(Snapshot* snap, size_t* out_len)
{
    size_t total_size = sizeof(uint32_t) * 2 + 256;
    FileEntry* curr = snap->files;
    while (curr) {
        total_size += (sizeof(FileEntry) - sizeof(void*) * 2);
        if (curr->num_blocks > 0 && curr->chunks != NULL)
            total_size += (sizeof(BlockTable) * curr->num_blocks);
        curr = curr->next;
    }

    void* buf = malloc(total_size);
    void* ptr = buf;

    memcpy(ptr, &snap->snapshot_id, sizeof(uint32_t)); ptr += sizeof(uint32_t);
    memcpy(ptr, &snap->file_count,  sizeof(uint32_t)); ptr += sizeof(uint32_t);
    memcpy(ptr, snap->message, 256);                   ptr += 256;

    curr = snap->files;
    while (curr) {
        size_t fixed_size = sizeof(FileEntry) - sizeof(void*) * 2;
        memcpy(ptr, curr, fixed_size);
        ptr += fixed_size;
        if (curr->num_blocks > 0 && curr->chunks != NULL) {
            size_t blocks_size = sizeof(BlockTable) * curr->num_blocks;
            memcpy(ptr, curr->chunks, blocks_size);
            ptr += blocks_size;
        }
        curr = curr->next;
    }

    *out_len = total_size;
    return buf;
}

void mgit_send(const char* id_str)
{
    Snapshot *snap = NULL;
    FileEntry *live_files = NULL;
    int live_mode = (id_str == NULL);

    if (live_mode) {
        // LIVE MODE: crawl directory, build in-memory snapshot without saving
        live_files = build_file_list_bfs(".", NULL);

        uint32_t file_count = 0;
        FileEntry *curr = live_files;
        while (curr) {
            file_count++;
            // Ensure every file has chunks so serialization includes sizes
            if (!curr->is_directory && curr->num_blocks > 0 && curr->chunks == NULL) {
                curr->chunks = calloc(1, sizeof(BlockTable));
                curr->chunks->compressed_size = (uint32_t)curr->size;
                curr->chunks->physical_offset = 0;
            }
            curr = curr->next;
        }

        snap = calloc(1, sizeof(Snapshot));
        snap->snapshot_id = get_current_head();
        snap->file_count = file_count;
        strncpy(snap->message, "live", sizeof(snap->message) - 1);
        snap->files = live_files;
    } else {
        // DISK MODE: stream an existing saved snapshot
        uint32_t id = (uint32_t)atoi(id_str);
        snap = load_snapshot_from_disk(id);
        if (!snap) {
            fprintf(stderr, "Error: Snapshot %u not found\n", id);
            exit(1);
        }
    }

    // 1. Handshake
    uint32_t magic = htonl(MAGIC_NUMBER);
    if (write_all(STDOUT_FILENO, &magic, 4) != 4) {
        fprintf(stderr, "Error: Failed to send handshake\n");
        exit(1);
    }

    // 2. Manifest (length-prefixed binary blob)
    size_t manifest_len;
    void *manifest_buf = serialize_snapshot(snap, &manifest_len);
    uint32_t net_len = htonl((uint32_t)manifest_len);
    write_all(STDOUT_FILENO, &net_len, 4);
    write_all(STDOUT_FILENO, manifest_buf, manifest_len);
    free(manifest_buf);

    // 3. File blobs in BFS order
    FileEntry *curr = snap->files;
    while (curr) {
        if (!curr->is_directory && curr->num_blocks > 0 && curr->chunks != NULL) {
            for (int i = 0; i < curr->num_blocks; i++) {
                if (curr->chunks[i].compressed_size == 0) continue;

                if (live_mode) {
                    // Read fresh from filesystem
                    FILE *fp = fopen(curr->path, "rb");
                    if (fp) {
                        uint8_t tmp[8192];
                        size_t n;
                        while ((n = fread(tmp, 1, sizeof(tmp), fp)) > 0)
                            write_all(STDOUT_FILENO, tmp, n);
                        fclose(fp);
                    }
                } else {
                    // Read from vault at stored offset
                    read_blob_from_vault(curr->chunks[i].physical_offset,
                                         curr->chunks[i].compressed_size,
                                         STDOUT_FILENO);
                }
            }
        }
        curr = curr->next;
    }

    // Cleanup
    if (live_mode) {
        free_file_list(live_files);
        free(snap);
    } else {
        free_snapshot(snap);
    }
}

void mgit_receive(const char* dest_path)
{
    // 1. Verify handshake
    uint32_t magic;
    if (read_all(STDIN_FILENO, &magic, 4) != 4) {
        fprintf(stderr, "Error: Failed to read handshake\n");
        exit(1);
    }
    if (ntohl(magic) != MAGIC_NUMBER) {
        fprintf(stderr, "Error: Invalid protocol handshake\n");
        exit(1);
    }

    // 2. Read manifest
    uint32_t net_len;
    if (read_all(STDIN_FILENO, &net_len, 4) != 4) {
        fprintf(stderr, "Error: Failed to read manifest length\n");
        exit(1);
    }
    size_t manifest_len = (size_t)ntohl(net_len);

    void *buf = malloc(manifest_len);
    if (!buf) { perror("malloc"); exit(1); }
    if (read_all(STDIN_FILENO, buf, manifest_len) != (ssize_t)manifest_len) {
        fprintf(stderr, "Error: Incomplete manifest\n");
        free(buf); exit(1);
    }

    // 3. Reconstruct Snapshot + FileEntry list from buffer
    void *ptr = buf;
    uint32_t snapshot_id, file_count;
    char message[256];

    memcpy(&snapshot_id, ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
    memcpy(&file_count,  ptr, sizeof(uint32_t)); ptr += sizeof(uint32_t);
    memcpy(message, ptr, 256);                   ptr += 256;
    (void)snapshot_id; // receiver assigns its own ID

    FileEntry *head = NULL, *tail = NULL;
    for (uint32_t i = 0; i < file_count; i++) {
        FileEntry *entry = calloc(1, sizeof(FileEntry));
        size_t fixed_size = sizeof(FileEntry) - sizeof(void*) * 2;
        memcpy(entry, ptr, fixed_size);
        ptr += fixed_size;
        if (entry->num_blocks > 0) {
            entry->chunks = malloc(sizeof(BlockTable) * entry->num_blocks);
            memcpy(entry->chunks, ptr, sizeof(BlockTable) * entry->num_blocks);
            ptr += sizeof(BlockTable) * entry->num_blocks;
        }
        entry->next = NULL;
        if (!head) head = tail = entry;
        else { tail->next = entry; tail = entry; }
    }
    free(buf);

    // 4. Set up destination directory with .mgit structure
    mkdir(dest_path, 0755);
    if (chdir(dest_path) == -1) { perror("chdir"); exit(1); }
    mgit_init();

    uint32_t new_id = get_current_head() + 1;

    // 5. Stream blobs from stdin into local vault; update physical_offset
    FILE *vault = fopen(".mgit/data.bin", "ab");
    if (!vault) { perror("fopen vault"); exit(1); }

    FileEntry *curr = head;
    while (curr) {
        if (!curr->is_directory && curr->num_blocks > 0 && curr->chunks != NULL) {
            for (int i = 0; i < curr->num_blocks; i++) {
                uint32_t size = curr->chunks[i].compressed_size;
                // Record the new local offset before writing
                long new_offset = ftell(vault);
                curr->chunks[i].physical_offset = (uint64_t)new_offset;

                uint8_t rbuf[8192];
                uint32_t remaining = size;
                while (remaining > 0) {
                    size_t to_read = remaining < sizeof(rbuf) ? remaining : sizeof(rbuf);
                    ssize_t n = read_all(STDIN_FILENO, rbuf, to_read);
                    if (n <= 0) break;
                    fwrite(rbuf, 1, (size_t)n, vault);
                    remaining -= (uint32_t)n;
                }
            }
        }
        curr = curr->next;
    }
    fclose(vault);

    // 6. Save manifest with new local ID and update HEAD
    Snapshot snap;
    snap.snapshot_id = new_id;
    snap.file_count = file_count;
    strncpy(snap.message, message, sizeof(snap.message) - 1);
    snap.message[sizeof(snap.message) - 1] = '\0';
    snap.files = head;

    store_snapshot_to_disk(&snap);
    update_head(new_id);

    free_file_list(head);
}
