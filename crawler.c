#include "mgit.h"
#include <dirent.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

void compute_hash(const char* path, uint8_t* output)
{
    int pipefd[2];
    if (pipe(pipefd) == -1) { perror("pipe"); exit(1); }

    pid_t pid = fork();
    if (pid == -1) { perror("fork"); exit(1); }

    if (pid == 0) {
        // Child: redirect stdout to write end
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        // Silence stderr
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull != -1) { dup2(devnull, STDERR_FILENO); close(devnull); }
        execlp("sha256sum", "sha256sum", path, NULL);
        exit(1);
    }

    // Parent: read 64-char hex string
    close(pipefd[1]);
    char hex[65] = {0};
    ssize_t total = 0;
    while (total < 64) {
        ssize_t n = read(pipefd[0], hex + total, 64 - total);
        if (n <= 0) break;
        total += n;
    }
    close(pipefd[0]);
    wait(NULL);

    // Convert hex to bytes
    for (int i = 0; i < 32; i++) {
        unsigned int byte = 0;
        sscanf(hex + 2 * i, "%02x", &byte);
        output[i] = (uint8_t)byte;
    }
}

FileEntry* find_in_prev(FileEntry* prev, const char* path)
{
    while (prev) {
        if (strcmp(prev->path, path) == 0)
            return prev;
        prev = prev->next;
    }
    return NULL;
}

FileEntry* find_in_current_by_inode(FileEntry* head, ino_t inode)
{
    while (head) {
        if (!head->is_directory && head->inode == inode)
            return head;
        head = head->next;
    }
    return NULL;
}

FileEntry* build_file_list_bfs(const char* root, FileEntry* prev_snap_files)
{
    FileEntry *head = NULL, *tail = NULL;

    // Create root "." entry
    FileEntry *root_entry = calloc(1, sizeof(FileEntry));
    strncpy(root_entry->path, ".", sizeof(root_entry->path) - 1);
    root_entry->is_directory = 1;
    root_entry->num_blocks = 0;
    root_entry->chunks = NULL;
    root_entry->next = NULL;

    struct stat st;
    if (lstat(root, &st) == 0) {
        root_entry->size = st.st_size;
        root_entry->mtime = st.st_mtime;
        root_entry->inode = st.st_ino;
    }
    head = tail = root_entry;

    // BFS: iterate list as we append new nodes to it
    FileEntry *current = head;
    while (current) {
        if (!current->is_directory) {
            current = current->next;
            continue;
        }

        DIR *dir = opendir(current->path);
        if (!dir) { current = current->next; continue; }

        struct dirent *dent;
        while ((dent = readdir(dir)) != NULL) {
            if (strcmp(dent->d_name, ".") == 0 ||
                strcmp(dent->d_name, "..") == 0 ||
                strcmp(dent->d_name, ".mgit") == 0)
                continue;

            // Build relative path
            char full_path[4096];
            if (strcmp(current->path, ".") == 0)
                snprintf(full_path, sizeof(full_path), "./%s", dent->d_name);
            else
                snprintf(full_path, sizeof(full_path), "%s/%s", current->path, dent->d_name);

            struct stat file_stat;
            if (lstat(full_path, &file_stat) == -1) continue;

            FileEntry *entry = calloc(1, sizeof(FileEntry));
            strncpy(entry->path, full_path, sizeof(entry->path) - 1);
            entry->size = file_stat.st_size;
            entry->mtime = file_stat.st_mtime;
            entry->inode = file_stat.st_ino;
            entry->next = NULL;

            if (S_ISDIR(file_stat.st_mode)) {
                entry->is_directory = 1;
                entry->num_blocks = 0;
                entry->chunks = NULL;
            } else {
                entry->is_directory = 0;
                entry->num_blocks = 1;

                // Quick check: unchanged from previous snapshot?
                FileEntry *prev_entry = find_in_prev(prev_snap_files, full_path);
                if (prev_entry &&
                    prev_entry->mtime == file_stat.st_mtime &&
                    prev_entry->size == file_stat.st_size &&
                    prev_entry->chunks != NULL) {
                    // Unchanged: reuse checksum and block info
                    memcpy(entry->checksum, prev_entry->checksum, 32);
                    entry->chunks = malloc(sizeof(BlockTable));
                    entry->chunks[0] = prev_entry->chunks[0];
                } else {
                    // Hard link check: same inode already in current list?
                    FileEntry *dup = find_in_current_by_inode(head, file_stat.st_ino);
                    if (dup != NULL) {
                        // Share checksum; vault block handled in mgit_snapshot
                        memcpy(entry->checksum, dup->checksum, 32);
                    } else {
                        // Deep check: compute SHA-256
                        compute_hash(full_path, entry->checksum);
                    }
                    entry->chunks = NULL; // Set later in mgit_snapshot
                }
            }

            tail->next = entry;
            tail = entry;
        }
        closedir(dir);
        current = current->next;
    }

    return head;
}

void free_file_list(FileEntry* head)
{
    while (head) {
        FileEntry *next = head->next;
        free(head->chunks);
        free(head);
        head = next;
    }
}
