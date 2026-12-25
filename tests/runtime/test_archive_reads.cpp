// ArchiveReads (shims/kernel32/checkpoint_io.h): byte-exact against a plain model under random seeks and reads,
// and far fewer descriptor reads than requests for LithTech's archive pattern (4 KB buffered refills, direct
// reads of 2 KB and more, a seek per sub-file).
#include "../../shims/kernel32/checkpoint_io.h"

#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <random>
#include <vector>

using shim::ArchiveReads;

namespace {

struct Harness {
    explicit Harness(int f) : fd(f) {}
    int fd;
    ArchiveReads cache;
    unsigned fd_reads = 0, fd_seeks = 0;
    ssize_t read(uint8_t* dst, size_t n) {
        return cache.read(dst, n,
            [&](void* p, size_t len) { ++fd_reads; return ::read(fd, p, len); },
            [&](off_t at) { ++fd_seeks; return ::lseek(fd, at, SEEK_SET); });
    }
    off_t seek(off_t off, int origin) {
        return cache.seek(off, origin, [&](off_t o) { return ::lseek(fd, o, SEEK_END); });
    }
};

}  // namespace

int main() {
    std::mt19937 rng(1234);
    const size_t file_size = 3 * 1024 * 1024 + 777;
    std::vector<uint8_t> data(file_size);
    for (auto& b : data) b = uint8_t(rng());
    FILE* tf = std::tmpfile();
    assert(tf);
    const int fd = fileno(tf);
    assert(::write(fd, data.data(), data.size()) == ssize_t(data.size()));
    assert(::lseek(fd, 0, SEEK_SET) == 0);

    // 1. Random operations against a model: position, returned counts and bytes must match.
    {
        Harness h(fd);
        off_t model = 0;
        std::vector<uint8_t> buf(700 * 1024);
        const size_t sizes[] = {0, 1, 7, 512, 2047, 2048, 4096, 4097, 14838, 16384, 65536, 300000, 700 * 1024};
        for (int step = 0; step < 20000; ++step) {
            const unsigned op = rng() % 10;
            if (op < 6) {
                const size_t n = sizes[rng() % (sizeof sizes / sizeof sizes[0])];
                const ssize_t got = h.read(buf.data(), n);
                const size_t expect = model >= off_t(file_size) ? 0 : std::min(n, file_size - size_t(model));
                assert(got == ssize_t(expect));
                assert(!expect || !std::memcmp(buf.data(), data.data() + model, expect));
                model += off_t(expect);
            } else if (op < 8) {
                const off_t to = off_t(rng() % (file_size + 5000));
                assert(h.seek(to, SEEK_SET) == to);
                model = to;
            } else if (op < 9) {
                const off_t delta = off_t(int(rng() % 200000) - 100000);
                const off_t to = model + delta;
                if (to < 0) {
                    assert(h.seek(delta, SEEK_CUR) == -1);
                } else {
                    assert(h.seek(delta, SEEK_CUR) == to);
                    model = to;
                }
            } else {
                const off_t back = off_t(rng() % 100000);
                assert(h.seek(-back, SEEK_END) == off_t(file_size) - back);
                model = off_t(file_size) - back;
            }
            assert(h.seek(0, SEEK_CUR) == model);
        }
        printf("PASS: 20000 random seeks/reads byte-identical (%u descriptor reads, %u seeks)\n", h.fd_reads, h.fd_seeks);
    }

    // 2. Overlapped reads move the descriptor and put it back: the cache must not notice.
    {
        Harness h(fd);
        uint8_t a[4096], b[4096];
        assert(h.read(a, 4096) == 4096);
        const off_t keep = ::lseek(fd, 0, SEEK_CUR);
        assert(::lseek(fd, 1000000, SEEK_SET) == 1000000 && ::read(fd, b, 100) == 100);
        assert(::lseek(fd, keep, SEEK_SET) == keep);
        assert(h.read(a, 4096) == 4096 && !std::memcmp(a, data.data() + 4096, 4096));
        assert(h.read(a, 4096) == 4096 && !std::memcmp(a, data.data() + 8192, 4096));
        puts("PASS: descriptor moved and restored by an overlapped read in between");
    }

    // 3. LithTech's archive reader: sub-files laid out back to back, each opened with a seek and read through a
    //    4 KB buffer (4 KB ReadFile refills; requests of 2 KB+ beyond the buffer go direct), plus a few random
    //    header peeks in between.
    {
        Harness h(fd);
        unsigned requests = 0;
        size_t offset = 0;
        std::vector<uint8_t> dst(512 * 1024);
        uint8_t refill[4096];
        while (offset + 200000 < file_size) {
            const size_t sub = 3000 + rng() % 190000;
            assert(h.seek(off_t(offset), SEEK_SET) == off_t(offset));
            size_t done = 0;
            while (done < sub) {
                const size_t ask = rng() % 3 ? 4096 : 2048 + rng() % 30000;
                const size_t n = std::min(ask, sub - done);
                if (n >= 2048 && ask != 4096) {
                    assert(h.read(dst.data(), n) == ssize_t(n));
                    assert(!std::memcmp(dst.data(), data.data() + offset + done, n));
                } else {
                    assert(h.read(refill, n) == ssize_t(n));
                    assert(!std::memcmp(refill, data.data() + offset + done, n));
                }
                done += n;
                ++requests;
            }
            if (rng() % 4 == 0) {  // header peek elsewhere, then back
                const off_t peek = off_t(rng() % (file_size - 64));
                assert(h.seek(peek, SEEK_SET) == peek && h.read(refill, 64) == 64);
                assert(!std::memcmp(refill, data.data() + peek, 64));
                ++requests;
            }
            offset += sub;
        }
        printf("PASS: archive pattern %u requests -> %u descriptor reads (%.1fx fewer), %.1f MB read for %.1f MB used\n",
               requests, h.fd_reads, double(requests) / h.fd_reads, h.cache.bytes / 1048576.0, offset / 1048576.0);
        assert(h.fd_reads * 4 < requests);
        assert(h.cache.bytes < offset + offset / 4 + 4 * 1024 * 1024);
    }

    // 4. Random 4 KB reads (no locality): never more than one small block per request.
    {
        Harness h(fd);
        uint8_t refill[4096];
        for (int i = 0; i < 500; ++i) {
            const off_t at = off_t(rng() % (file_size - 4096));
            assert(h.seek(at, SEEK_SET) == at && h.read(refill, 4096) == 4096);
            assert(!std::memcmp(refill, data.data() + at, 4096));
        }
        assert(h.cache.bytes <= 500ull * ArchiveReads::min_block);
        printf("PASS: 500 random 4 KB reads -> %.1f MB from the descriptor (no runaway read-ahead)\n",
               h.cache.bytes / 1048576.0);
    }

    // 5. EOF and errors.
    {
        Harness h(fd);
        uint8_t b[64];
        assert(h.seek(0, SEEK_END) == off_t(file_size));
        assert(h.read(b, 64) == 0);
        assert(h.seek(-10, SEEK_END) == off_t(file_size) - 10);
        assert(h.read(b, 64) == 10 && !std::memcmp(b, data.data() + file_size - 10, 10));
        assert(h.read(b, 64) == 0);
        assert(h.seek(-1, SEEK_SET) == -1 && errno == EINVAL);
        assert(h.seek(0, SEEK_CUR) == off_t(file_size));
        Harness bad(-1);
        assert(bad.read(b, 64) == -1);
        puts("PASS: end of file, short tail, negative seek rejected, read error reported");
    }
    fclose(tf);
}
