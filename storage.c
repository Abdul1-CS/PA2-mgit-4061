#include "mgit.h"
#include <errno.h>

// --- Helper Functions ---
uint32_t get_current_head()
{
    // TODO: Read the integer from ".mgit/HEAD" and return it. Return 0 if it fails.
    FILE *fp = fopen(".mgit/HEAD", "r"); // read mode
    if (fp == NULL)
    {
        perror("Error while opening HEAD file");
        return 0;
    }
    uint32_t head_id;
    fscanf(fp, "%u", &head_id);
    fclose(fp);
    return head_id;
}

void free_snapshot(Snapshot *snap)
{
    if (!snap)
        return;
    FileEntry *curr = snap->files;
    while (curr)
    {
        FileEntry *next = curr->next;
        free(curr->chunks); // Free chunks array if allocated
        free(curr);
        curr = next;
    }
    free(snap);
}

void update_head(uint32_t new_id)
{
    // TODO: Overwrite ".mgit/HEAD" with the new_id.
    FILE *fp = fopen(".mgit/HEAD", "w"); // write mode
    if (fp == NULL)
    {
        perror("Error while opening HEAD file: ");
        exit(1);
    }
    fprintf(fp, "%u", new_id); // write the new_id as a string for easier debugging
    fclose(fp);
}

// --- Blob Storage (Raw) ---
void write_blob_to_vault(const char *filepath, BlockTable *block)
{
    // TODO: Open `filepath` for reading (rb).
    // TODO: Open `.mgit/data.bin` for APPENDING (ab).
    // TODO: Use ftell() to record the current end of the vault into block->physical_offset.
    // TODO: Read the file bytes and write them into the vault. Update block->size.
    FILE *in_fp = fopen(filepath, "rb");
    if (in_fp == NULL)
    {
        perror("Error while opening input file");
        exit(1);
    }
    FILE *out_fp = fopen(".mgit/data.bin", "ab");
    if (out_fp == NULL)
    {
        perror("Error while opening data bin: ");
        exit(1);
    }

    long offset = ftell(out_fp);
    block->physical_offset = offset;

    uint8_t buf[4096]; // 4KB buffer
    size_t bytes_read;
    while ((bytes_read = fread(buf, 1, sizeof(buf), in_fp)) > 0)
    {
        fwrite(buf, 1, bytes_read, out_fp);
        block->compressed_size += bytes_read;
    }

    fclose(in_fp);
    fclose(out_fp);
}

void read_blob_from_vault(uint64_t offset, uint32_t size, int out_fd)
{
    // TODO: Open the vault, fseek() to the physical_offset.
    // TODO: Read `size` bytes and write them to `out_fd` using the write_all() helper.
    FILE *vault_fp = fopen(".mgit/data.bin", "rb");
    if (vault_fp == NULL)
    {
        perror("Error while opening data bin: ");
        exit(1);
    }
    fseek(vault_fp, offset, SEEK_SET);
    uint8_t buf[4096]; // 4KB buffer
    size_t bytes_to_read = size;
    while (bytes_to_read > 0)
    {
        size_t bytes_read = fread(buf, 1, bytes_to_read < sizeof(buf) ? bytes_to_read : sizeof(buf), vault_fp);
        // Logic of fread: reading up to the size of buffer, but not if bytes_to_read is <, logic was given
        // condition bytes_to_read > 0 ensures that we stop once we've read all data into output buffer
        size_t bytes_written = write_all(out_fd, buf, bytes_read);
        if (bytes_written == -1)
        {
            perror("Error while writing to output fd: ");
            fclose(vault_fp);
            exit(1);
        }
        bytes_to_read -= bytes_written;
    }
    fclose(vault_fp);
}

// --- Snapshot Management ---

    // TODO: Serialize the Snapshot struct and its linked list of FileEntry/BlockTables
    // into a binary file inside `.mgit/snapshots/snap_XXX.bin`.
    void store_snapshot_to_disk(Snapshot * snap)
    {
        char path[64];
        snprintf(path, sizeof(path), ".mgit/snapshots/snap_%03d.bin", snap->snapshot_id);

        FILE *fp = fopen(path, "wb");
        if (fp == NULL)
        {
            perror("Error opening snapshot file for writing: ");
            exit(1);
        }

        // Snapshot header
        fwrite(&snap->snapshot_id, sizeof(uint32_t), 1, fp);
        fwrite(&snap->file_count, sizeof(uint32_t), 1, fp);
        fwrite(snap->message, sizeof(char), 256, fp);

        // Write each FileEntry
        FileEntry *curr = snap->files;
        while (curr)
        {
            // Write fixed fields, skip pointers (next and chunks)
            fwrite(curr, sizeof(FileEntry) - sizeof(void *) * 2, 1, fp);

            // Write chunks array
            if (curr->num_blocks > 0)
                fwrite(curr->chunks, sizeof(BlockTable), curr->num_blocks, fp);

            curr = curr->next;
        }

        fclose(fp);
    }


Snapshot *load_snapshot_from_disk(uint32_t id)
{
    // TODO: Read a `snap_XXX.bin` file and reconstruct the Snapshot struct
    // and its FileEntry linked list in heap memory.

    // same structure as store_snapshot but in reverse with rb and fread, plus malloc for every piece reconstructed
    char path[64];
    snprintf(path, sizeof(path), ".mgit/snapshots/snap_%03d.bin", id);

    FILE *fp = fopen(path, "rb");
    if (fp == NULL)
    {
        perror("Error while opening snapshot for reading: ");
        return NULL;
    }
    Snapshot *snap = malloc(sizeof(Snapshot));
    if (snap == NULL)
    {
        perror("Error failed malloc for snapshot: ");
        fclose(fp);
        return NULL;
    }
    snap->files = NULL;
    FileEntry *last_entry = NULL;
    // Read snapshot header
    fread(&snap->snapshot_id, sizeof(uint32_t), 1, fp);
    fread(&snap->file_count, sizeof(uint32_t), 1, fp);
    fread(snap->message, sizeof(char), 256, fp);

    // Read each FileEntry
    for (uint32_t i = 0; i < snap->file_count; i++)
    {
        FileEntry *entry = malloc(sizeof(FileEntry));
        if (entry == NULL)
        {
            perror("Error failed to malloc file entry: ");
            // Free previously allocated entries and snapshot before returning
            FileEntry *curr = snap->files;
            while (curr)
            {
                FileEntry *next = curr->next;
                free(curr->chunks); // Free chunks array if allocated
                free(curr);
                curr = next;
            }
            free(snap);
            fclose(fp);
            return NULL;
        }
        // Read fixed fields
        fread(entry, sizeof(FileEntry) - sizeof(void *) * 2, 1, fp);
        // only read if >0
        if (entry->num_blocks > 0)
        {
            entry->chunks = malloc(sizeof(BlockTable) * entry->num_blocks);
            if (entry->chunks == NULL)
            {
                perror("Error failed to malloc chunks: ");
                // free the previously allocated entries and snapshots
                FileEntry *curr = snap->files;
                while (curr)
                {
                    FileEntry *next = curr->next;
                    free(curr->chunks); // Free chunks if allocated
                    free(curr);
                    curr = next;
                }
                free(snap);
                fclose(fp);
                return NULL;
            }
            fread(entry->chunks, sizeof(BlockTable), entry->num_blocks, fp);
        }
        else
        {
            entry->chunks = NULL;
        }

        entry->next = NULL;
        if (last_entry == NULL)
        {
            snap->files = entry; // First entry -> head of the list
        }
        else
        {
            last_entry->next = entry; // connect the new entry to the list
        }
        last_entry = entry;
    }
    fclose(fp);
    return snap;
}

void chunks_recycle(uint32_t target_id)
{
    // TODO: Garbage Collection (The Vacuum)
    // 1. Load the oldest snapshot (target_id) and the newest snapshot (HEAD).
    // 2. Iterate through the oldest snapshot's files.
    // 3. If a chunk's physical_offset is NOT being used by ANY file in the HEAD snapshot,
    //    it is "stalled". Zero out those specific bytes in `data.bin`.

    Snapshot *old_snapshot = load_snapshot_from_disk(target_id);
    Snapshot *curr_snapshot = load_snapshot_from_disk(get_current_head());

    // Iterate through old snapshot's files
    FileEntry *old_ptr = old_snapshot->files;
    FILE *vault_fp = fopen(".mgit/data.bin", "r+b");
    if (vault_fp == NULL)
    {
        perror("Error while opening data bin for recycling: ");
        exit(1);
    }
    while (old_ptr)
    {
        if (!old_ptr->is_directory && old_ptr->num_blocks > 0) // is a file and occupies space in data.bin
        {
            for (int i = 0; i < old_ptr->num_blocks; i++)
            {
                uint64_t old_offset = old_ptr->chunks[i].physical_offset;
                int in_use = 0;
                FileEntry *curr_ptr = curr_snapshot->files;
                while (curr_ptr)
                {
                    if (!curr_ptr->is_directory && curr_ptr->num_blocks > 0)
                    {
                        for (int j = 0; j < curr_ptr->num_blocks; j++)
                        {
                            if (curr_ptr->chunks[j].physical_offset == old_offset) // if offsets match, then the chunk array is still in use
                            {
                                in_use = 1;
                                break;
                            }
                        }
                    }
                    curr_ptr = curr_ptr->next;
                }
                if (in_use != 1)
                {
                    fseek(vault_fp, old_offset, SEEK_SET);
                    uint8_t null_buffer[4096] = {0};
                    size_t bytes_to_zero = old_ptr->chunks[i].compressed_size;
                    while (bytes_to_zero > 0)
                    {
                        size_t chunk_size = bytes_to_zero < sizeof(null_buffer) ? bytes_to_zero : sizeof(null_buffer);
                        fwrite(null_buffer, 1, chunk_size, vault_fp);
                        bytes_to_zero -= chunk_size;
                    }
                }
            }
        }
        old_ptr = old_ptr->next;
    }
    fclose(vault_fp);
    free_snapshot(old_snapshot);
    free_snapshot(curr_snapshot);
}

void mgit_snapshot(const char *msg)
{

    // TODO: 1. Get current HEAD ID and calculate next_id. Load previous files for crawling.

    uint32_t curr_head = get_current_head();
    uint32_t next_id = curr_head + 1;
    Snapshot *prev_snapshot = NULL;
    if (curr_head > 0)
    {
        prev_snapshot = load_snapshot_from_disk(curr_head);
    }

    // TODO: 2. Call build_file_list_bfs() to get the new directory state.
    FileEntry *new_file_states = build_file_list_bfs(".", prev_snapshot ? prev_snapshot->files : NULL);

    // TODO: 3. Iterate through the new file list.
    // - If a file has data (chunks) but its size is 0, it needs to be written to the vault.
    // - CRITICAL: Check for Hard Links! If another file in the *current* list with the same
    //   inode was already written to the vault, copy its offset and size. DO NOT write twice!
    // - Call write_blob_to_vault() for new files.

    FileEntry *curr = new_file_states;
    while (curr)
    {
        if (!curr->is_directory && curr->num_blocks > 0 && curr->chunks == NULL)
        { // new or changed file — needs to be written to vault
            BlockTable *block = malloc(sizeof(BlockTable) * curr->num_blocks);
            if (block == NULL)
            {
                perror("Error while mallocing block table for snapshot: ");
                exit(1);
            }
            block->compressed_size = 0;
            block->physical_offset = 0;
            // check for hard link duplicates (deduplication)
            FileEntry *duplicate = find_in_current_by_inode(new_file_states, curr->inode);
            if (duplicate != NULL && duplicate != curr && duplicate->chunks != NULL && duplicate->chunks->physical_offset != 0)
            {

                block->physical_offset = duplicate->chunks[0].physical_offset;
                block->compressed_size = duplicate->chunks[0].compressed_size;
            }

            else
            {
                write_blob_to_vault(curr->path, block);
            }
            curr->chunks = block;
        }
        curr = curr->next;
    }
    // TODO: 4. Call store_snapshot_to_disk() and update_head().

    Snapshot new_snapshot;
    strncpy(new_snapshot.message, msg, 255);
    new_snapshot.message[255] = '\0';
    new_snapshot.snapshot_id = next_id;
    new_snapshot.files = new_file_states;
    curr = new_file_states;
    uint32_t file_count = 0;
    while(curr) {
            file_count++;
        curr = curr->next;
    }
    new_snapshot.file_count = file_count;
    store_snapshot_to_disk(&new_snapshot);


    update_head(next_id);


    // TODO: 6. Enforce MAX_SNAPSHOT_HISTORY (5). If exceeded, call chunks_recycle()
    //          and delete the oldest manifest file using remove().
    if (next_id > MAX_SNAPSHOT_HISTORY)
    {

        uint32_t old_id = next_id - MAX_SNAPSHOT_HISTORY;
        chunks_recycle(old_id);
        // remove path as similar to path snprintf in store_snapshot_to_disk func
        char old_path[64];
        snprintf(old_path, sizeof(old_path), ".mgit/snapshots/snap_%03d.bin", old_id);
        remove(old_path);
    }

    // TODO: 5. Free memory.
    free_snapshot(prev_snapshot);
    free_file_list(new_file_states);
}


static void print_entries(FileEntry *curr)
{
    while (curr) {
        if (curr->is_directory) {
            printf("D|%s|%lld|0|\n", curr->path, (long long)curr->size);
        } else {
            if (curr->num_blocks > 0 && curr->chunks != NULL) {
                printf("F|%s|%lld|%d|%llu:%u\n",
                       curr->path, (long long)curr->size, curr->num_blocks,
                       (unsigned long long)curr->chunks[0].physical_offset,
                       curr->chunks[0].compressed_size);
            } else {
                printf("F|%s|%lld|%d|\n",
                       curr->path, (long long)curr->size, curr->num_blocks);
            }
        }
        curr = curr->next;
    }
}

void mgit_show(const char* id_str)
{
    if (id_str == NULL) {
        //crawl against HEAD
        uint32_t head_id = get_current_head();
        Snapshot *prev_snap = (head_id > 0) ? load_snapshot_from_disk(head_id) : NULL;
        FileEntry *prev_files = prev_snap ? prev_snap->files : NULL;

        printf("=== LIVE VIEW ===\n");
        FileEntry *files = build_file_list_bfs(".", prev_files);
        print_entries(files);
        free_file_list(files);
        if (prev_snap) free_snapshot(prev_snap);
    } else {
        uint32_t id = (uint32_t)atoi(id_str);
        Snapshot *snap = load_snapshot_from_disk(id);
        if (!snap) {
            fprintf(stderr, "Error: Snapshot %u not found\n", id);
            exit(1);
        }
        printf("=== SNAPSHOT %u: %s ===\n", snap->snapshot_id, snap->message);
        print_entries(snap->files);
        free_snapshot(snap);
    }
}
