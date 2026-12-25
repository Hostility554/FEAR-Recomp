#include "../../shims/kernel32/checkpoint_io.h"
#include <cassert>
#include <cstdio>
#include <fcntl.h>
#include <string>

int main() {
    using shim::CheckpointWrites;
    assert(shim::checkpoint_path("C:/Users/Public/Documents/Monolith Productions/FEAR/Save/Player/quicksave.sav"));
    assert(!shim::checkpoint_path("C:/FEAR/FEARL_1.Arch00"));
    assert(!shim::checkpoint_path("C:/Users/Public/Documents/Monolith Productions/FEAR/settings.cfg"));
    const char* profile = "C:\\Users\\Public\\Documents\\Monolith Productions\\FEAR\\Profiles\\Player.txt";
    assert(shim::checkpoint_path(profile) && !shim::checkpoint_path(profile,false));
    assert(!shim::checkpoint_path("C:/Users/Public/Documents/Monolith Productions/FEAR/profiles.bak/test"));
    CheckpointWrites q;
    q.enabled = true;
    std::vector<uint8_t> expected, actual;
    auto sink = [&](const uint8_t* p, size_t n) -> ssize_t {
        actual.insert(actual.end(), p, p+n);
        return ssize_t(n);
    };
    for (unsigned i = 0; i < 8192; ++i) {
        uint8_t src[60];
        for (unsigned j = 0; j < sizeof src; ++j) src[j] = uint8_t(i ^ j);
        expected.insert(expected.end(), src, src+sizeof src);
        assert(q.append(src,sizeof src,sink) == sizeof src);
    }
    assert(q.drain(sink) && actual==expected && q.writes==4);
    printf("PASS: %u small writes batched into %u, byte-identical\n",q.requests,q.writes);
    for (unsigned bytes : {327736u, 393264u, 655448u}) {
        CheckpointWrites save;
        save.enabled = true;
        save.capacity = CheckpointWrites::save_capacity;
        std::vector<uint8_t> data(bytes), disk;
        for (unsigned j=0; j<bytes; ++j) data[j] = uint8_t(j ^ (j >> 8));
        auto write = [&](const uint8_t* p, size_t n) -> ssize_t {
            disk.insert(disk.end(), p, p+n);
            return ssize_t(n);
        };
        for (unsigned j=0; j<bytes; j+=65528) {
            unsigned n = std::min(65528u, bytes-j);
            assert(save.append(data.data()+j,n,write)==n);
        }
        assert(save.drain(write) && disk==data);
        assert(save.writes==(bytes<=save.capacity ? 1u : 2u));
    }
    puts("PASS: checkpoint-sized streams and capacity rollover");
    assert(q.append(expected.data(), 10, sink)==10);
    int i=0;
    auto fault = [&](const uint8_t* p, size_t n) -> ssize_t {
        ++i;
        if (i==1) { errno=EINTR; return -1; }
        if (i==2) return sink(p,3);
        errno=ENOSPC;
        return -1;
    };
    assert(!q.drain(fault) && errno==ENOSPC && q.pending.size()==7);
    assert(q.drain(sink));
    assert(q.append(expected.data(),expected.size(),sink)==ssize_t(expected.size()));
    assert(q.pending.empty());
    auto out=expected;
    out.insert(out.end(),expected.begin(),expected.begin()+10);
    out.insert(out.end(),expected.begin(),expected.end());
    assert(actual==out);
    q.enabled=false;
    assert(q.append(expected.data(),1,sink)==1 && actual.size()==out.size()+1);
    q.enabled=true;
    FILE* file=std::tmpfile();
    assert(file);
    int fd=fileno(file);
    auto fdwrite=[&](const uint8_t* p,size_t n) { return ::write(fd,p,n); };
    assert(q.append(expected.data(),1024,fdwrite)==1024 && q.drain(fdwrite));
    assert(lseek(fd,5,SEEK_SET)==5);
    assert(q.append(expected.data()+20,4,fdwrite)==4 && q.drain(fdwrite));
    assert(lseek(fd,0,SEEK_SET)==0);
    std::vector<uint8_t> data(1024);
    assert(::read(fd,data.data(),data.size())==1024);
    expected.resize(1024);
    for(int k=0;k<4;++k) expected[5+k]=expected[20+k];
    assert(data==expected);
    assert(lseek(fd,0,SEEK_SET)==0);
    std::vector<uint8_t> big(256*1024);
    for (size_t j=0; j<big.size(); ++j) big[j]=uint8_t((j*13)^(j>>9));
    assert(::write(fd,big.data(),big.size())==ssize_t(big.size()));
    shim::CheckpointReads reader;
    auto source=[&](void* p,size_t n){ return ::read(fd,p,n); };
    assert(reader.seek(fd,0,SEEK_SET)==0);
    std::vector<uint8_t> dst(big.size());
    for (size_t j=0; j<big.size(); j+=16)
        assert(reader.read(dst.data()+j,16,source)==16);
    assert(reader.requests==16384 && reader.reads==4 && dst==big);
    assert(reader.read(dst.data(),1,source)==0);
    assert(reader.seek(fd,65,SEEK_SET)==65);
    assert(reader.read(dst.data(),15,source)==15);
    assert(reader.seek(fd,0,SEEK_CUR)==80);
    assert(reader.seek(fd,-200,SEEK_CUR)<0);
    assert(reader.seek(fd,-10,SEEK_CUR)==70);
    assert(reader.read(dst.data(),4,source)==4);
    assert(reader.read(dst.data()+4,150000,source)==150000);
    assert(!std::memcmp(dst.data(),big.data()+70,150004));
    assert(reader.seek(fd,-9,SEEK_END)==off_t(big.size()-9));
    assert(reader.read(dst.data(),30,source)==9);
    assert(!std::memcmp(dst.data(),big.data()+big.size()-9,9));
    assert(reader.read(dst.data(),0,source)==0);
    puts("PASS: 16384 small reads in 4 transfers, logical seek, EOF, large reads");
    fclose(file);
    puts("PASS: short/interrupted writes, disk-full retry, large/direct writes, seek and overwrite");

    // FEAR 1 save stream: placeholder chunk header, body in tiny writes, GetPos, seek back, patch the
    // header, seek to the end. Mirrors File::seek in shims/kernel32/file.cpp.
    {
        FILE* tf = std::tmpfile();
        assert(tf);
        const int tfd = fileno(tf);
        CheckpointWrites w;
        w.enabled = true;
        w.capacity = 4096;
        auto wr = [&](const void* p, size_t n) { return ::write(tfd, p, n); };
        auto rw = [&](size_t back) { return ::lseek(tfd, -off_t(back), SEEK_CUR) >= 0; };
        auto seek = [&](off_t off, int origin) -> off_t {
            if (!w.pending.empty() && origin != SEEK_END) {
                const off_t start = ::lseek(tfd, 0, SEEK_CUR);
                const off_t target = origin == SEEK_SET ? off : start + off_t(w.cursor) + off;
                if (w.seek_within(start, target)) return target;
            }
            return w.drain(wr, rw) ? ::lseek(tfd, off, origin) : -1;
        };
        std::vector<uint8_t> model;
        auto put = [&](off_t at, const void* p, size_t n) {
            if (model.size() < size_t(at) + n) model.resize(size_t(at) + n);
            std::memcpy(model.data() + at, p, n);
        };
        off_t pos = 0;
        for (uint32_t chunk = 0; chunk < 300; ++chunk) {
            const off_t header = seek(0, SEEK_CUR);
            assert(header == pos);
            const uint32_t zero[2] = {0, 0};
            assert(w.append(reinterpret_cast<const uint8_t*>(zero), 8, wr, rw) == 8);
            put(pos, zero, 8);
            pos += 8;
            const size_t len = 1 + (chunk * 37) % 700;
            std::vector<uint8_t> body(len);
            for (size_t j = 0; j < len; ++j) body[j] = uint8_t(chunk * 7 + j);
            for (size_t j = 0; j < len; j += 3) {
                const size_t n = std::min<size_t>(3, len - j);
                assert(w.append(body.data() + j, n, wr, rw) == ssize_t(n));
                put(pos, body.data() + j, n);
                pos += off_t(n);
            }
            const off_t end = seek(0, SEEK_CUR);
            assert(end == pos);
            assert(seek(header, SEEK_SET) == header);
            const uint32_t patch[2] = {uint32_t(end), chunk};
            assert(w.append(reinterpret_cast<const uint8_t*>(patch), 8, wr, rw) == 8);
            put(header, patch, 8);
            assert(seek(end, SEEK_SET) == end);
        }
        // The file header lies outside the window by now: written out, patched, back to the end.
        assert(seek(0, SEEK_SET) == 0);
        const uint32_t magic = 0x52414546;
        assert(w.append(reinterpret_cast<const uint8_t*>(&magic), 4, wr, rw) == 4);
        put(0, &magic, 4);
        assert(seek(pos, SEEK_SET) == pos);
        assert(seek(-5, SEEK_CUR) == pos - 5 && seek(5, SEEK_CUR) == pos);
        assert(w.drain(wr, rw) && ::lseek(tfd, 0, SEEK_CUR) == pos);
        std::vector<uint8_t> disk(model.size());
        assert(::lseek(tfd, 0, SEEK_SET) == 0 && ::read(tfd, disk.data(), disk.size()) == ssize_t(disk.size()));
        assert(disk == model);
        assert(w.writes < w.requests / 100);
        printf("PASS: back-patched save chunks: %u requests -> %u writes (%u window seeks), byte-identical\n",
               w.requests, w.writes, w.window_seeks);
        fclose(tf);
    }
    // A failed window write rewinds to the window start and keeps the window; the retry rewrites it in place.
    {
        FILE* tf = std::tmpfile();
        assert(tf);
        const int tfd = fileno(tf);
        CheckpointWrites w;
        w.enabled = true;
        auto wr = [&](const void* p, size_t n) { return ::write(tfd, p, n); };
        auto rw = [&](size_t back) { return ::lseek(tfd, -off_t(back), SEEK_CUR) >= 0; };
        const char text[] = "0123456789";
        assert(w.append(reinterpret_cast<const uint8_t*>(text), 10, wr, rw) == 10);
        assert(w.seek_within(0, 4) && w.cursor == 4);
        int calls = 0;
        auto flaky = [&](const void* p, size_t n) -> ssize_t {
            if (++calls == 1) return ::write(tfd, p, 3);
            errno = ENOSPC;
            return -1;
        };
        assert(!w.drain(flaky, rw) && errno == ENOSPC && w.pending.size() == 10 && w.cursor == 4);
        assert(::lseek(tfd, 0, SEEK_CUR) == 0);
        assert(w.drain(wr, rw) && ::lseek(tfd, 0, SEEK_CUR) == 4);
        char back[10];
        assert(::lseek(tfd, 0, SEEK_SET) == 0 && ::read(tfd, back, 10) == 10 && !std::memcmp(back, text, 10));
        fclose(tf);
        puts("PASS: failed window write rewinds and retries in place");
    }
}
