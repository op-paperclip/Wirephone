#include "RawWadVfs.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_spi_flash.h"
#include "esp_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mbedtls/sha256.h"
}

namespace WiPhonePrBoom {
namespace RawWadVfs {
namespace {

const char* const BASE_PATH = "/wad";
const char* const FILE_PATH = "/doom1.wad";
const size_t IO_CHUNK_SIZE = 4096;
const size_t FILE_COUNT = 2;

struct FileState {
    bool used;
    off_t position;
};

struct Context {
    const esp_partition_t* partition;
    size_t wadOffset;
    size_t wadSize;
    SemaphoreHandle_t mutex;
    FileState files[FILE_COUNT];
    uint8_t ioBuffer[IO_CHUNK_SIZE];
    bool mounted;
};

Context context;

class Lock {
public:
    explicit Lock(SemaphoreHandle_t mutex) : mutex_(mutex), locked_(false) {
        if (mutex_)
            locked_ = xSemaphoreTake(mutex_, portMAX_DELAY) == pdTRUE;
    }

    ~Lock() {
        if (locked_)
            xSemaphoreGive(mutex_);
    }

    bool locked() const { return locked_; }

private:
    SemaphoreHandle_t mutex_;
    bool locked_;
};

uint32_t readLe32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
}

bool exactPath(const char* path) {
    return path && strcmp(path, FILE_PATH) == 0;
}

bool validFd(int fd) {
    return fd >= 0 && static_cast<size_t>(fd) < FILE_COUNT && context.files[fd].used;
}

bool partitionRead(size_t offset, void* destination, size_t size) {
    if ((size && !destination) || offset > context.wadSize ||
        size > context.wadSize - offset)
        return false;
    return esp_partition_read(context.partition,
                              context.wadOffset + offset,
                              destination,
                              size) == ESP_OK;
}

int wadOpen(void*, const char* path, int flags, int mode) {
    (void)mode;
    if (!exactPath(path)) {
        errno = ENOENT;
        return -1;
    }
    if ((flags & O_ACCMODE) != O_RDONLY ||
        (flags & (O_CREAT | O_TRUNC | O_APPEND)) != 0) {
        errno = EROFS;
        return -1;
    }

    Lock lock(context.mutex);
    if (!lock.locked()) {
        errno = EIO;
        return -1;
    }
    for (size_t index = 0; index < FILE_COUNT; ++index) {
        if (!context.files[index].used) {
            context.files[index].used = true;
            context.files[index].position = 0;
            return static_cast<int>(index);
        }
    }
    errno = EMFILE;
    return -1;
}

int wadClose(void*, int fd) {
    Lock lock(context.mutex);
    if (!lock.locked() || !validFd(fd)) {
        errno = EBADF;
        return -1;
    }
    context.files[fd].used = false;
    context.files[fd].position = 0;
    return 0;
}

ssize_t wadRead(void*, int fd, void* destination, size_t size) {
    if (size && !destination) {
        errno = EFAULT;
        return -1;
    }

    Lock lock(context.mutex);
    if (!lock.locked() || !validFd(fd)) {
        errno = EBADF;
        return -1;
    }

    FileState& file = context.files[fd];
    if (file.position < 0) {
        errno = EINVAL;
        return -1;
    }
    const size_t position = static_cast<size_t>(file.position);
    if (position >= context.wadSize || size == 0)
        return 0;

    size_t remaining = context.wadSize - position;
    if (size < remaining)
        remaining = size;

    size_t completed = 0;
    uint8_t* output = static_cast<uint8_t*>(destination);
    while (completed < remaining) {
        size_t chunk = remaining - completed;
        if (chunk > IO_CHUNK_SIZE)
            chunk = IO_CHUNK_SIZE;
        if (!partitionRead(position + completed, output + completed, chunk)) {
            errno = EIO;
            return -1;
        }
        completed += chunk;
    }

    file.position += static_cast<off_t>(completed);
    return static_cast<ssize_t>(completed);
}

ssize_t wadWrite(void*, int, const void*, size_t) {
    errno = EROFS;
    return -1;
}

off_t wadSeek(void*, int fd, off_t offset, int origin) {
    Lock lock(context.mutex);
    if (!lock.locked() || !validFd(fd)) {
        errno = EBADF;
        return static_cast<off_t>(-1);
    }

    int64_t base;
    if (origin == SEEK_SET)
        base = 0;
    else if (origin == SEEK_CUR)
        base = context.files[fd].position;
    else if (origin == SEEK_END)
        base = static_cast<int64_t>(context.wadSize);
    else {
        errno = EINVAL;
        return static_cast<off_t>(-1);
    }

    int64_t position;
    if (offset >= 0) {
        if (static_cast<uint64_t>(offset) > context.wadSize - static_cast<size_t>(base)) {
            errno = EINVAL;
            return static_cast<off_t>(-1);
        }
        position = base + static_cast<int64_t>(offset);
    } else {
        const uint64_t magnitude = static_cast<uint64_t>(-(offset + 1)) + 1u;
        if (magnitude > static_cast<uint64_t>(base)) {
            errno = EINVAL;
            return static_cast<off_t>(-1);
        }
        position = base - static_cast<int64_t>(magnitude);
    }
    context.files[fd].position = static_cast<off_t>(position);
    return context.files[fd].position;
}

void fillStat(struct stat* result) {
    memset(result, 0, sizeof(*result));
    result->st_mode = S_IFREG | 0444;
    result->st_size = static_cast<off_t>(context.wadSize);
}

int wadFstat(void*, int fd, struct stat* result) {
    if (!result) {
        errno = EFAULT;
        return -1;
    }
    Lock lock(context.mutex);
    if (!lock.locked() || !validFd(fd)) {
        errno = EBADF;
        return -1;
    }
    fillStat(result);
    return 0;
}

int wadStat(void*, const char* path, struct stat* result) {
    if (!exactPath(path)) {
        errno = ENOENT;
        return -1;
    }
    if (!result) {
        errno = EFAULT;
        return -1;
    }
    fillStat(result);
    return 0;
}

int wadAccess(void*, const char* path, int mode) {
    if (!exactPath(path)) {
        errno = ENOENT;
        return -1;
    }
    if (mode & W_OK) {
        errno = EROFS;
        return -1;
    }
    if (mode & X_OK) {
        errno = EACCES;
        return -1;
    }
    return 0;
}

bool validateHash(const Config& config) {
    mbedtls_sha256_context sha;
    uint8_t actual[32];
    mbedtls_sha256_init(&sha);
    if (mbedtls_sha256_starts_ret(&sha, 0) != 0) {
        mbedtls_sha256_free(&sha);
        return false;
    }

    size_t position = 0;
    while (position < config.wadSize) {
        size_t chunk = config.wadSize - position;
        if (chunk > IO_CHUNK_SIZE)
            chunk = IO_CHUNK_SIZE;
        if (!partitionRead(position, context.ioBuffer, chunk) ||
            mbedtls_sha256_update_ret(&sha, context.ioBuffer, chunk) != 0) {
            mbedtls_sha256_free(&sha);
            return false;
        }
        position += chunk;
    }

    const bool finished = mbedtls_sha256_finish_ret(&sha, actual) == 0;
    mbedtls_sha256_free(&sha);
    return finished && memcmp(actual, config.wadSha256, sizeof(actual)) == 0;
}

bool validateDirectory(const Config& config) {
    uint8_t header[12];
    if (!partitionRead(0, header, sizeof(header)) || memcmp(header, "IWAD", 4) != 0)
        return false;

    const uint32_t lumpCount = readLe32(header + 4);
    const uint32_t directoryOffset = readLe32(header + 8);
    if (directoryOffset > config.wadSize ||
        lumpCount > (config.wadSize - directoryOffset) / 16u)
        return false;

    for (uint32_t index = 0; index < lumpCount; ++index) {
        uint8_t entry[16];
        const size_t entryOffset = static_cast<size_t>(directoryOffset) +
                                   static_cast<size_t>(index) * sizeof(entry);
        if (!partitionRead(entryOffset, entry, sizeof(entry)))
            return false;
        const uint32_t lumpOffset = readLe32(entry);
        const uint32_t lumpSize = readLe32(entry + 4);
        if (lumpOffset > config.wadSize || lumpSize > config.wadSize - lumpOffset)
            return false;
    }
    return true;
}

}  // namespace

bool mount(const Config& config, const char*& error) {
    error = NULL;
    if (context.mounted) {
        error = "ALREADY_MOUNTED";
        return false;
    }
    if (config.partitionAddress != 0x00010000u ||
        config.partitionSize != 0x00640000u ||
        config.wadAddress != 0x00200000u ||
        (config.wadAddress & 0xFFFu) != 0u ||
        config.wadSize > LONG_MAX) {
        error = "LAYOUT";
        return false;
    }

    const size_t wadOffset = config.wadAddress - config.partitionAddress;
    if (wadOffset > config.partitionSize ||
        config.wadSize > config.partitionSize - wadOffset ||
        config.wadAddress > spi_flash_get_chip_size() ||
        config.wadSize > spi_flash_get_chip_size() - config.wadAddress) {
        error = "RANGE";
        return false;
    }

    const esp_partition_t* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, "app0");
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (!partition || !running ||
        partition->address != config.partitionAddress ||
        partition->size != config.partitionSize ||
        running->address != partition->address ||
        running->size != partition->size) {
        error = "PARTITION";
        return false;
    }

    memset(&context, 0, sizeof(context));
    context.partition = partition;
    context.wadOffset = wadOffset;
    context.wadSize = config.wadSize;
    context.mutex = xSemaphoreCreateMutex();
    if (!context.mutex) {
        error = "MUTEX";
        return false;
    }
    if (!validateDirectory(config)) {
        vSemaphoreDelete(context.mutex);
        context.mutex = NULL;
        error = "WAD_DIRECTORY";
        return false;
    }
    if (!validateHash(config)) {
        vSemaphoreDelete(context.mutex);
        context.mutex = NULL;
        error = "WAD_SHA256";
        return false;
    }

    esp_vfs_t operations;
    memset(&operations, 0, sizeof(operations));
    operations.flags = ESP_VFS_FLAG_CONTEXT_PTR;
    operations.open_p = wadOpen;
    operations.close_p = wadClose;
    operations.read_p = wadRead;
    operations.write_p = wadWrite;
    operations.lseek_p = wadSeek;
    operations.fstat_p = wadFstat;
    operations.stat_p = wadStat;
    operations.access_p = wadAccess;
    if (esp_vfs_register(BASE_PATH, &operations, &context) != ESP_OK) {
        vSemaphoreDelete(context.mutex);
        context.mutex = NULL;
        error = "VFS_REGISTER";
        return false;
    }
    context.mounted = true;
    return true;
}

bool unmount(const char*& error) {
    error = NULL;
    if (!context.mounted)
        return true;

    {
        Lock lock(context.mutex);
        if (!lock.locked()) {
            error = "MUTEX";
            return false;
        }
        for (size_t index = 0; index < FILE_COUNT; ++index) {
            if (context.files[index].used) {
                error = "OPEN_FILES";
                return false;
            }
        }
    }

    if (esp_vfs_unregister(BASE_PATH) != ESP_OK) {
        error = "VFS_UNREGISTER";
        return false;
    }
    context.mounted = false;
    vSemaphoreDelete(context.mutex);
    context.mutex = NULL;
    return true;
}

bool isMounted() {
    return context.mounted;
}

}  // namespace RawWadVfs
}  // namespace WiPhonePrBoom
