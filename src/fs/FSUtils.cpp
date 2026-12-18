#include "fs/FSUtils.h"
#include "fs/CFile.hpp"
#include "utils/logger.h"
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int32_t FSUtils::LoadFileToMem(const char *filepath, uint8_t **inbuffer, uint32_t *size) {
    //! always initialze input
    *inbuffer = NULL;
    if (size)
        *size = 0;

    int32_t iFd = open(filepath, O_RDONLY);
    if (iFd < 0)
        return -1;

    uint32_t filesize = lseek(iFd, 0, SEEK_END);
    lseek(iFd, 0, SEEK_SET);

    uint8_t *buffer = (uint8_t *) memalign(0x40, filesize);
    if (buffer == NULL) {
        close(iFd);
        return -2;
    }

    uint32_t blocksize = 0x100000;
    uint32_t done      = 0;
    int32_t readBytes  = 0;

    while (done < filesize) {
        if (done + blocksize > filesize) {
            blocksize = filesize - done;
        }
        readBytes = read(iFd, buffer + done, blocksize);
        if (readBytes <= 0)
            break;
        done += readBytes;
    }

    close(iFd);

    if (done != filesize) {
        free(buffer);
        buffer = nullptr;
        return -3;
    }

    *inbuffer = buffer;

    //! sign is optional input
    if (size) {
        *size = filesize;
    }

    return filesize;
}

int32_t FSUtils::CheckFile(const char *filepath) {
    if (!filepath)
        return 0;

    struct stat filestat {};

    char dirnoslash[strlen(filepath) + 2];
    snprintf(dirnoslash, sizeof(dirnoslash), "%s", filepath);

    while (dirnoslash[strlen(dirnoslash) - 1] == '/')
        dirnoslash[strlen(dirnoslash) - 1] = '\0';

    char *notRoot = strrchr(dirnoslash, '/');
    if (!notRoot) {
        strcat(dirnoslash, "/");
    }

    if (stat(dirnoslash, &filestat) == 0)
        return 1;

    return 0;
}

int32_t FSUtils::CreateSubfolder(const char *fullpath) {
    if (!fullpath)
        return 0;

    int32_t result = 0;

    char dirnoslash[strlen(fullpath) + 1];
    strcpy(dirnoslash, fullpath);

    int32_t pos = strlen(dirnoslash) - 1;
    while (dirnoslash[pos] == '/') {
        dirnoslash[pos] = '\0';
        pos--;
    }

    if (CheckFile(dirnoslash)) {
        return 1;
    } else {
        char parentpath[strlen(dirnoslash) + 2];
        strcpy(parentpath, dirnoslash);
        char *ptr = strrchr(parentpath, '/');

        if (!ptr) {
            //!Device root directory (must be with '/')
            strcat(parentpath, "/");
            struct stat filestat;
            if (stat(parentpath, &filestat) == 0)
                return 1;

            return 0;
        }

        ptr++;
        ptr[0] = '\0';

        result = CreateSubfolder(parentpath);
    }

    if (!result)
        return 0;

    if (mkdir(dirnoslash, 0777) == -1) {
        return 0;
    }

    return 1;
}

int32_t FSUtils::saveBufferToFile(const char *path, void *buffer, uint32_t size) {
    CFile file(path, CFile::WriteOnly);
    if (!file.isOpen()) {
        DEBUG_FUNCTION_LINE_ERR("Failed to open %s\n", path);
        return 0;
    }
    int32_t written = file.write((const uint8_t *) buffer, size);
    file.close();
    return written;
}

bool FSUtils::copyFile(const std::string &in, const std::string &out) {
    int source = open(in.c_str(), O_RDONLY);
    if (source < 0) {
        DEBUG_FUNCTION_LINE_ERR("Failed to open source %s", in.c_str());
        return false;
    }

    // Each copy owns its temporary file, including across concurrent attempts.
    std::string temporaryPath = out + ".tmp.XXXXXX";
    int destination = mkstemp(temporaryPath.data());
    if (destination < 0) {
        DEBUG_FUNCTION_LINE_ERR("Failed to create temporary copy for %s", out.c_str());
        close(source);
        return false;
    }

    constexpr size_t bufferSize = 16 * 1024;
    auto *buffer = static_cast<char *>(malloc(bufferSize * 2));
    bool success = buffer != nullptr;
    auto readChunk = [](int descriptor, char *data, size_t length) {
        ssize_t result;
        do {
            result = read(descriptor, data, length);
        } while (result < 0 && errno == EINTR);
        return result;
    };

    while (success) {
        ssize_t size = readChunk(source, buffer, bufferSize);
        if (size <= 0) {
            success = size == 0;
            break;
        }
        ssize_t offset = 0;
        while (offset < size) {
            ssize_t written = write(destination, buffer + offset, size - offset);
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written <= 0) {
                success = false;
                break;
            }
            offset += written;
        }
    }
    if (close(source) != 0) {
        success = false;
    }
    if (close(destination) != 0) {
        success = false;
    }

    // Reopen and compare every byte before publishing the destination.
    if (success) {
        source      = open(in.c_str(), O_RDONLY);
        destination = open(temporaryPath.c_str(), O_RDONLY);
        success     = source >= 0 && destination >= 0;
        while (success) {
            ssize_t sourceSize = readChunk(source, buffer, bufferSize);
            if (sourceSize < 0) {
                success = false;
                break;
            }
            ssize_t offset = 0;
            while (offset < sourceSize) {
                ssize_t size = readChunk(destination, buffer + bufferSize + offset, sourceSize - offset);
                if (size <= 0) {
                    success = false;
                    break;
                }
                offset += size;
            }
            if (!success || memcmp(buffer, buffer + bufferSize, sourceSize) != 0) {
                success = false;
                break;
            }
            if (sourceSize == 0) {
                success = readChunk(destination, buffer + bufferSize, 1) == 0;
                break;
            }
        }
        if (source >= 0 && close(source) != 0) {
            success = false;
        }
        if (destination >= 0 && close(destination) != 0) {
            success = false;
        }
    }

    free(buffer);
    if (success && rename(temporaryPath.c_str(), out.c_str()) == 0) {
        return true;
    }
    DEBUG_FUNCTION_LINE_ERR("Failed to copy and verify %s -> %s", in.c_str(), out.c_str());
    remove(temporaryPath.c_str());
    return false;
}
