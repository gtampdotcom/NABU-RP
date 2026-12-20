#include <stdbool.h>
#include <sys/stat.h>
#include "untar.h"
#include "esp_log.h"

// Tag for ESP main application logging.
#define UNTARTAG  "tar"


const char *empty_string = "";
FILE *fp_writer = NULL;

int parse_header(const unsigned char buffer[512], header_t *header)
{
    memcpy(header, buffer, sizeof(header_t));

    return 0;
}

static void log_error(const char *message)
{
    ESP_LOGE(UNTARTAG, "ERROR: %s", message);
}

static void log_debug(const char *message)
{
    ESP_LOGD(UNTARTAG, "DEBUG: %s", message);
}

unsigned long long decode_base256(const unsigned char *buffer)
{
    return 0;
}

static void dump_hex(const char *ptr, int length)
{
    int i = 0;
    ESP_LOGD(UNTARTAG, "DUMP: ");

    while(i < length)
    {
        ESP_LOGD(UNTARTAG, "%c", (ptr[i] >= 0x20 ? ptr[i] : '.'));
        i++;
    }

    //printf("\n");

    i = 0;
    while(i < length)
    {
        ESP_LOGD(UNTARTAG, "%X ", ptr[i]);
        i++;
    }

    //printf("\n\n");
}

char *trim(char *raw, int length)
{
    int i = 0;
    int j = length - 1;
    int isEmpty = 0;

    // Determine left padding.
    while((raw[i] == 0 || raw[i] == ' '))
    {
        i++;

        if(i >= length)
        {
            isEmpty = 1;
            break;
        }
    }

    if(isEmpty == 1)
        return empty_string;

    // Determine right padding.
    while((raw[j] == 0 || raw[j] == ' '))
    {
        j--;

        if(j <= i)
            break;
    }

    // Place the terminator.
    raw[j + 1] = 0;

    // Return an offset pointer.
    return &raw[i];
}

int translate_header(header_t *raw_header, header_translated_t *parsed)
{
    char buffer[101];
    char *bufferPtr;
    const int R_OCTAL = 8;

    //

    // Build the full path from the ustar prefix (offset 345, 155 bytes) and
    // filename (offset 0, 100 bytes).  Many tar implementations split long
    // paths across these two fields: full_path = prefix + "/" + filename.
    {
        char prefixBuf[156];
        memcpy(prefixBuf, raw_header->prefix, 155);
        prefixBuf[155] = 0;
        char *prefixPtr = trim(prefixBuf, 155);

        memcpy(buffer, raw_header->filename, 100);
        bufferPtr = trim(buffer, 100);

        if (prefixPtr[0] != 0) {
            snprintf(parsed->filename, sizeof(parsed->filename), "%s/%s", prefixPtr, bufferPtr);
        } else {
            strncpy(parsed->filename, bufferPtr, sizeof(parsed->filename) - 1);
            parsed->filename[sizeof(parsed->filename) - 1] = 0;
        }
    }

    //

    memcpy(buffer, raw_header->filemode, 8);
    bufferPtr = trim(buffer, 8);

    if(IS_BASE256_ENCODED(buffer) != 0)
        parsed->filemode = decode_base256((const unsigned char *)bufferPtr);
    else
        parsed->filemode = strtoull(bufferPtr, NULL, R_OCTAL);

    //

    memcpy(buffer, raw_header->uid, 8);
    bufferPtr = trim(buffer, 8);

    if(IS_BASE256_ENCODED(buffer) != 0)
        parsed->uid = decode_base256((const unsigned char *)bufferPtr);
    else
        parsed->uid = strtoull(bufferPtr, NULL, R_OCTAL);

    //

    memcpy(buffer, raw_header->gid, 8);
    bufferPtr = trim(buffer, 8);

    if(IS_BASE256_ENCODED(buffer) != 0)
        parsed->gid = decode_base256((const unsigned char *)bufferPtr);
    else
        parsed->gid = strtoull(bufferPtr, NULL, R_OCTAL);

    //

    memcpy(buffer, raw_header->filesize, 12);
    bufferPtr = trim(buffer, 12);

    if(IS_BASE256_ENCODED(buffer) != 0)
        parsed->filesize = decode_base256((const unsigned char *)bufferPtr);
    else
        parsed->filesize = strtoull(bufferPtr, NULL, R_OCTAL);

    //

    memcpy(buffer, raw_header->mtime, 12);
    bufferPtr = trim(buffer, 12);

    if(IS_BASE256_ENCODED(buffer) != 0)
        parsed->mtime = decode_base256((const unsigned char *)bufferPtr);
    else
        parsed->mtime = strtoull(bufferPtr, NULL, R_OCTAL);

    //

    memcpy(buffer, raw_header->checksum, 8);
    bufferPtr = trim(buffer, 8);

    if(IS_BASE256_ENCODED(buffer) != 0)
        parsed->checksum = decode_base256((const unsigned char *)bufferPtr);
    else
        parsed->checksum = strtoull(bufferPtr, NULL, R_OCTAL);

    //

    parsed->type = get_type_from_char(raw_header->type);

    memcpy(buffer, raw_header->link_target, 100);
    bufferPtr = trim(buffer, 100);
    strcpy(parsed->link_target, bufferPtr);
    parsed->link_target[strlen(bufferPtr)] = 0;

    //

    memcpy(buffer, raw_header->ustar_indicator, 6);
    bufferPtr = trim(buffer, 6);
    strcpy(parsed->ustar_indicator, bufferPtr);
    parsed->ustar_indicator[strlen(bufferPtr)] = 0;

    //

    memcpy(buffer, raw_header->ustar_version, 2);
    bufferPtr = trim(buffer, 2);
    strcpy(parsed->ustar_version, bufferPtr);
    parsed->ustar_version[strlen(bufferPtr)] = 0;

    if(strcmp(parsed->ustar_indicator, "ustar") == 0)
    {
        //

        memcpy(buffer, raw_header->user_name, 32);
        bufferPtr = trim(buffer, 32);
        strcpy(parsed->user_name, bufferPtr);
        parsed->user_name[strlen(bufferPtr)] = 0;

        //

        memcpy(buffer, raw_header->group_name, 32);
        bufferPtr = trim(buffer, 32);
        strcpy(parsed->group_name, bufferPtr);
        parsed->group_name[strlen(bufferPtr)] = 0;

        //

        memcpy(buffer, raw_header->device_major, 8);
        bufferPtr = trim(buffer, 8);

        if(IS_BASE256_ENCODED(buffer) != 0)
            parsed->device_major = decode_base256((const unsigned char *)bufferPtr);
        else
            parsed->device_major = strtoull(bufferPtr, NULL, R_OCTAL);

        //

        memcpy(buffer, raw_header->device_minor, 8);
        bufferPtr = trim(buffer, 8);

        if(IS_BASE256_ENCODED(buffer) != 0)
            parsed->device_minor = decode_base256((const unsigned char *)bufferPtr);
        else
            parsed->device_minor = strtoull(bufferPtr, NULL, R_OCTAL);
    }
    else
    {
        strcpy(parsed->user_name, "");
        strcpy(parsed->group_name, "");

        parsed->device_major = 0;
        parsed->device_minor = 0;
    }

    return 0;
}

static int read_block(FILE *fp, unsigned char *buffer)
{
    char message[200];
    int numRead;

    numRead = fread(buffer, 1, TAR_BLOCK_SIZE, fp);
    if(numRead < TAR_BLOCK_SIZE)
    {
        snprintf(message, 200, "Read has stopped short at (%d) count "
                               "rather than (%d). Quitting under error.",
                               numRead, TAR_BLOCK_SIZE);

        log_error(message);
        return -1;
    }

    return 0;
}

int read_tar(const char *root_dir, const char *filePath, entry_callbacks_t *entryCallbacks, void *context_data)
{
    unsigned char buffer[TAR_BLOCK_SIZE + 1];
    int header_checked = 0;
    int i;

    FILE *fp;

    header_t header;
    header_translated_t header_translated;

    int numBlocks;
    int currentDataSize;
    int entryIndex = 0;
    int emptyCount = 0;

    buffer[TAR_BLOCK_SIZE] = 0;

    if((fp = fopen(filePath, "rb")) == NULL)
    {
        log_error("Could not open archive.");
        return -1;
    }

    // The end of the file is represented by two empty entries (which we
    // expediently identify by filename length).
    while(emptyCount < 2)
    {
        if(read_block(fp, buffer) != 0)
        {
            return -6;
            //break;
        }

        // If we haven't yet determined what format to support, read the
        // header of the next entry, now. This should be done only at the
        // top of the archive.

        if(parse_header(buffer, &header) != 0)
        {
            log_error("Could not understand the header of the first entry in the TAR.");
            return -3;
        }

        else if(strlen(header.filename) == 0)
            emptyCount++;

        else
        {
            if(translate_header(&header, &header_translated) != 0)
            {
                log_error("Could not translate header.");
                return -4;
            }

            if(entryCallbacks->header_cb(root_dir, &header_translated, entryIndex, context_data) != 0)
            {
                log_error("Header callback failed.");
                return -5;
            }

            i = 0;
            int receivedBytes = 0;
            numBlocks = GET_NUM_BLOCKS(header_translated.filesize);
            while(i < numBlocks)
            {
                if(read_block(fp, buffer) != 0)
                {
                    log_error("Could not read block. File too short.");
                    return -6;
                }

                if(i >= numBlocks - 1)
                    currentDataSize = get_last_block_portion_size(header_translated.filesize);
                else
                    currentDataSize = TAR_BLOCK_SIZE;

                buffer[currentDataSize] = 0;

                if(entryCallbacks->data_cb(&header_translated, entryIndex, context_data, buffer, currentDataSize) != 0)
                {
                    log_error("Data callback failed.");
                    return -7;
                }

                i++;
                receivedBytes += currentDataSize;
            }

            if(entryCallbacks->end_cb(&header_translated, entryIndex, context_data) != 0)
            {
                log_error("End callback failed.");
                return -5;
            }
        }

        entryIndex++;
    }

    fclose(fp);

    return 0;
}

void dump_header(header_translated_t *header)
{
    ESP_LOGD(UNTARTAG, "===========================================\n");
    ESP_LOGD(UNTARTAG, "      filename: %s\n", header->filename);
    ESP_LOGD(UNTARTAG, "      filemode: 0%o (%llu)\n", (unsigned int)header->filemode, header->filemode);
    ESP_LOGD(UNTARTAG, "           uid: 0%o (%llu)\n", (unsigned int)header->uid, header->uid);
    ESP_LOGD(UNTARTAG, "           gid: 0%o (%llu)\n", (unsigned int)header->gid, header->gid);
    ESP_LOGD(UNTARTAG, "      filesize: 0%o (%llu)\n", (unsigned int)header->filesize, header->filesize);
    ESP_LOGD(UNTARTAG, "         mtime: 0%o (%llu)\n", (unsigned int)header->mtime, header->mtime);
    ESP_LOGD(UNTARTAG, "      checksum: 0%o (%llu)\n", (unsigned int)header->checksum, header->checksum);
    ESP_LOGD(UNTARTAG, "          type: %d\n", header->type);
    ESP_LOGD(UNTARTAG, "   link_target: %s\n", header->link_target);
    //printf("\n");

    ESP_LOGD(UNTARTAG, "     ustar ind: %s\n", header->ustar_indicator);
    ESP_LOGD(UNTARTAG, "     ustar ver: %s\n", header->ustar_version);
    ESP_LOGD(UNTARTAG, "     user name: %s\n", header->user_name);
    ESP_LOGD(UNTARTAG, "    group name: %s\n", header->group_name);
    ESP_LOGD(UNTARTAG, "device (major): %llu\n", header->device_major);
    ESP_LOGD(UNTARTAG, "device (minor): %llu\n", header->device_minor);
    //printf("\n");

    ESP_LOGD(UNTARTAG, "  data blocks = %d\n", GET_NUM_BLOCKS(header->filesize));
    ESP_LOGD(UNTARTAG, "  last block portion = %d\n", get_last_block_portion_size(header->filesize));
    ESP_LOGD(UNTARTAG, "===========================================\n");
    //printf("\n");
}

enum entry_type_e get_type_from_char(char raw_type)
{
    switch(raw_type)
    {
        case TAR_T_NORMAL1:
        case TAR_T_NORMAL2:
            return T_NORMAL;

        case TAR_T_HARD:
            return T_HARDLINK;

        case TAR_T_SYMBOLIC:
            return T_SYMBOLIC;

        case TAR_T_CHARSPECIAL:
            return T_CHARSPECIAL;

        case TAR_T_BLOCKSPECIAL:
            return T_CHARSPECIAL;

        case TAR_T_DIRECTORY:
            return T_DIRECTORY;

        case TAR_T_FIFO:
            return T_FIFO;

        case TAR_T_CONTIGUOUS:
            return T_CONTIGUOUS;

        case TAR_T_GLOBALEXTENDED:
            return T_GLOBALEXTENDED;

        case TAR_T_EXTENDED:
            return T_EXTENDED;
    }

    return T_OTHER;
}

int inline get_last_block_portion_size(int filesize)
{
    const int partial = filesize % TAR_BLOCK_SIZE;
    return (partial > 0 ? partial : TAR_BLOCK_SIZE);
}

// Recursively create all directories in path (like mkdir -p).
static void mkdirs(const char *path)
{
    char tmp[512];
    strncpy(tmp, path, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            struct stat s;
            if (stat(tmp, &s) != 0)
                mkdir(tmp, 0775);
            *p = '/';
        }
    }
    // Create the final component if it's a directory path.
    struct stat s;
    if (stat(tmp, &s) != 0)
        mkdir(tmp, 0775);
}

// Ensure the parent directory of filePath exists.
static void ensure_parent_dir(const char *filePath)
{
    char tmp[512];
    strncpy(tmp, filePath, sizeof(tmp) - 1);
    tmp[sizeof(tmp) - 1] = 0;

    // Find the last '/' — everything before it is the parent directory.
    char *lastSlash = strrchr(tmp, '/');
    if (lastSlash && lastSlash != tmp) {
        *lastSlash = 0;
        mkdirs(tmp);
    }
}

int entry_header_cb(const char *root_dir, header_translated_t *proper, int entry_index, void *context_data)
{
    dump_header(proper);
    char filePath[512] = "";
    strcat(filePath, root_dir);
    strcat(filePath, "/");
    strcat(filePath, proper->filename);

    if(proper->type == T_NORMAL)
    {
        // Ensure parent directories exist (tar may omit explicit directory entries).
        ensure_parent_dir(filePath);

        if((fp_writer = fopen(filePath, "wb")) == NULL)
        {
            ESP_LOGE(UNTARTAG, "Could not open [%s] for write.", filePath);
            return -1;
        }
    }
    else if(proper->type == T_DIRECTORY)
    {
        // Remove trailing slash for stat/mkdir (some tar entries end with '/').
        int len = strlen(filePath);
        if (len > 1 && filePath[len - 1] == '/')
            filePath[len - 1] = 0;

        mkdirs(filePath);
    }
    else
        ESP_LOGD(UNTARTAG, "Not writing non-normal file.\n\n");

    return 0;
}

int entry_data_cb(header_translated_t *proper, int entry_index, void *context_data, unsigned char *block, int length)
{
    if(fp_writer != NULL)
        fwrite(block, length, 1, fp_writer);

    return 0;
}

int entry_end_cb(header_translated_t *proper, int entry_index, void *context_data)
{
    if(fp_writer != NULL)
    {
        fclose(fp_writer);
        fp_writer = NULL;
    }

    return 0;
}

int untar(const char *rootDir, const char *tarFile)
{
    entry_callbacks_t entryCallbacks = { entry_header_cb, entry_data_cb, entry_end_cb };

    return(read_tar(rootDir, tarFile, &entryCallbacks, NULL));
}
