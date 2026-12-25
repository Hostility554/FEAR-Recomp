#pragma once
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

namespace shim {
bool flush_before_close(uint32_t handle);

// FEAR 1 player data lives in C:\Users\Public\Documents\Monolith Productions\FEAR: saves under Save\,
// profiles under Profiles\. Both directory separators are normalised.
inline bool checkpoint_path(std::string path, bool include_profiles = true) {
    for (auto& c : path) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c == '/') c = '\\';
    }
    return path.find("\\monolith productions\\fear\\save\\") != std::string::npos ||
           (include_profiles && path.find("\\monolith productions\\fear\\profiles\\") != std::string::npos);
}

// Read cache for the game's own read-only files (FEAR 1's .Arch00 archives). LithTech reads them through a
// 4 KB buffer of its own: a 4 KB ReadFile per refill while it streams a sub-file, a direct ReadFile for
// requests of 2 KB and more, and a seek to every sub-file - over 15,000 SD reads (8.5 s) per level load.
// CheckpointReads (64 KB read-ahead, dropped on every seek) doubled that. Here a seek only moves the logical
// position, reads that fall inside the cached block cost nothing, and the next fill grows only while reads
// continue where the last one from the descriptor ended, so random access never reads more than one small
// block. The descriptor position is tracked (fd_pos) and only moved when a fill or direct read needs it.
struct ArchiveReads {
    static constexpr size_t min_block = 16 * 1024, max_block = 256 * 1024;
    std::vector<uint8_t> block;
    off_t block_start = 0;
    size_t block_len = 0;
    off_t pos = 0;            // logical file position
    off_t fd_pos = -1;        // descriptor position, -1 if unknown (the first read positions it)
    off_t last_end = -1;      // file offset where the last descriptor read ended
    size_t next = min_block;  // size of the next fill
    uint64_t requests = 0, reads = 0, bytes = 0;

    template<class Reader, class Seeker>
    ssize_t read(uint8_t* dst, size_t size, Reader read_fd, Seeker seek_fd) {
        ++requests;
        size_t copied = 0;
        while (copied < size) {
            const off_t block_end = block_start + off_t(block_len);
            if (block_len && pos >= block_start && pos < block_end) {
                const size_t n = std::min(size - copied, size_t(block_end - pos));
                std::memcpy(dst + copied, block.data() + (pos - block_start), n);
                copied += n;
                pos += off_t(n);
                continue;
            }
            next = pos == last_end ? std::min(next * 2, max_block) : min_block;
            if (fd_pos != pos) {
                if (seek_fd(pos) != pos) {
                    fd_pos = -1;
                    return copied ? ssize_t(copied) : -1;
                }
                fd_pos = pos;
            }
            const size_t want = size - copied;
            const bool direct = want >= next;
            if (!direct && block.size() < max_block) block.resize(max_block);
            ssize_t n;
            do n = direct ? read_fd(dst + copied, want) : read_fd(block.data(), next);
            while (n < 0 && errno == EINTR);
            if (n <= 0) return copied ? ssize_t(copied) : n;
            ++reads;
            bytes += uint64_t(n);
            fd_pos += off_t(n);
            last_end = fd_pos;
            if (direct) {
                pos += off_t(n);
                return ssize_t(copied + size_t(n));  // short only at the end of the file
            }
            block_start = pos;
            block_len = size_t(n);
        }
        return ssize_t(copied);
    }
    // seek_end(offset) moves the descriptor to offset from the end and returns the new position.
    template<class SeekEnd>
    off_t seek(off_t offset, int origin, SeekEnd seek_end) {
        off_t target = 0;
        if (origin == SEEK_SET) {
            target = offset;
        } else if (origin == SEEK_CUR) {
            if (__builtin_add_overflow(pos, offset, &target)) target = -1;
        } else if (origin == SEEK_END) {
            target = seek_end(offset);
            if (target < 0) { fd_pos = -1; return target; }
            fd_pos = target;
        } else {
            target = -1;
        }
        if (target < 0) {
            errno = EINVAL;
            return -1;
        }
        pos = target;
        return pos;
    }
};

// Only used on synchronous, read-only profile/save handles. The descriptor
// can be ahead of the guest by unread() bytes, including at physical EOF.
struct CheckpointReads {
    static constexpr size_t capacity = 64 * 1024;
    std::vector<uint8_t> data;
    size_t pos = 0, end = 0;
    unsigned requests = 0, reads = 0;
    size_t unread() const { return end - pos; }
    template<class Reader>
    ssize_t read(uint8_t* dst, size_t size, Reader source) {
        ++requests;
        size_t copied = 0;
        while (copied < size) {
            if (!unread()) {
                const bool direct = size - copied >= capacity;
                if (!direct && data.empty()) data.resize(capacity);
                ++reads;
                ssize_t n = direct ? source(dst + copied, size - copied) : source(data.data(), capacity);
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) return copied ? ssize_t(copied) : n;
                if (direct) return ssize_t(copied) + n;
                pos = 0;
                end = size_t(n);
            }
            const size_t n = unread() < size - copied ? unread() : size - copied;
            std::memcpy(dst + copied, data.data() + pos, n);
            copied += n;
            pos += n;
        }
        return ssize_t(copied);
    }
    off_t seek(int fd, off_t offset, int origin) {
        if (origin == SEEK_CUR && !offset) {
            const off_t at = ::lseek(fd, 0, SEEK_CUR);
            return at < 0 ? at : at - off_t(unread());
        }
        if (origin == SEEK_CUR && __builtin_sub_overflow(offset, off_t(unread()), &offset)) {
            errno = EINVAL;
            return -1;
        }
        const off_t at = ::lseek(fd, offset, origin);
        if (at >= 0) pos = end = 0;
        return at;
    }
};
// Write-back window for a synchronous save/user-data handle. pending holds the file bytes
// [start, start + pending.size()) that are not on disk yet; while it is non-empty the descriptor waits at start
// and the logical file position is start + cursor. LithTech's save stream back-patches every chunk header
// (GetPos, Seek back, write 8 bytes, Seek to the end): seeks inside the window only move the cursor
// (seek_within), so a FEAR 1 checkpoint (2.3 MB in 185,000 writes and 8,000 seeks) reaches the SD card in
// one write instead of 8,000.
struct CheckpointWrites {
    static constexpr size_t save_capacity = 4 * 1024 * 1024;
    size_t capacity = 128 * 1024;
    std::vector<uint8_t> pending;
    size_t cursor = 0;  // <= pending.size()
    uint64_t bytes = 0, ticks = 0;
    unsigned requests = 0, writes = 0, window_seeks = 0;
    bool enabled = false;

    // For callers that never move the cursor back (the descriptor cannot be rewound).
    struct NoRewind {
        bool operator()(size_t) const { return false; }
    };

    // Writes the window out and leaves the descriptor at the logical position; rewind(n) moves the
    // descriptor n bytes back. On failure the window survives for a retry: with a working rewind the
    // descriptor goes back to the window start (rewriting the same bytes there is harmless); without one,
    // the bytes that reached the disk are dropped so that a retry never duplicates them.
    template<class Writer, class Rewind = NoRewind>
    bool drain(Writer write_bytes, Rewind rewind = {}) {
        size_t offset = 0;
        while (offset < pending.size()) {
            ++writes;
            auto n = write_bytes(pending.data() + offset, pending.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                const int error = n ? errno : EIO;
                if (offset && !rewind(offset)) {
                    pending.erase(pending.begin(), pending.begin() + offset);
                    cursor = cursor > offset ? cursor - offset : 0;
                }
                errno = error;
                return false;
            }
            offset += size_t(n);
        }
        const size_t back = pending.size() - cursor;
        pending.clear();
        cursor = 0;
        return !back || rewind(back);
    }

    // Puts size bytes at the cursor: overwrites window bytes, then extends the window. A write that does not
    // fit writes the window out first; one at least a window long goes straight to the descriptor.
    template<class Writer, class Rewind = NoRewind>
    ssize_t append(const uint8_t* src, size_t size, Writer write_bytes, Rewind rewind = {}) {
        ++requests;
        bytes += size;
        if ((!enabled || size > capacity - cursor) && !drain(write_bytes, rewind)) return -1;
        if (!enabled || size >= capacity) {
            ++writes;
            return write_bytes(src, size);
        }
        if (size) {
            if (pending.empty()) pending.reserve(capacity);
            const size_t overlap = std::min(size, pending.size() - cursor);
            std::memcpy(pending.data() + cursor, src, overlap);
            pending.insert(pending.end(), src + overlap, src + size);
            cursor += size;
        }
        return ssize_t(size);
    }

    // A seek to target while the window starts at file offset start: inside the window (its end included)
    // only the cursor moves. False when the target lies outside; then drain and move the descriptor.
    bool seek_within(off_t start, off_t target) {
        if (pending.empty() || target < start || target - start > off_t(pending.size())) return false;
        cursor = size_t(target - start);
        ++window_seeks;
        return true;
    }
};
} // namespace shim
