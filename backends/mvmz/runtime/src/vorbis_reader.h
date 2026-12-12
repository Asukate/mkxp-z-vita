#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

// File-backed Vorbis source. The decoder frequently probes single bytes and
// seeks backwards within the last Ogg page during sample-count detection.
// Keep those operations local, with one contiguous read per window.
class VorbisReader {
public:
    VorbisReader(FILE *file, uint32_t bytes, const uint8_t *key)
        : file_(file), length_(bytes), start_(key ? 16 : 0) {
        if (key) std::memcpy(key_, key, sizeof(key_));
    }
    VorbisReader(const VorbisReader &) = delete;
    VorbisReader &operator=(const VorbisReader &) = delete;
    ~VorbisReader() { std::fclose(file_); }

    int byte() {
        if (cursor_ - offset_ >= count_ && !refill()) return EOF;
        return buffer_[cursor_++ - offset_];
    }

    bool read(uint8_t *dst, int n) {
        if (n < 0 || uint32_t(n) > length_ - cursor_) return false;
        while (n) {
            if (cursor_ - offset_ >= count_ && !refill()) return false;
            const uint32_t chunk = std::min(uint32_t(n), count_ - (cursor_ - offset_));
            std::memcpy(dst, buffer_ + (cursor_ - offset_), chunk);
            cursor_ += chunk;
            dst += chunk;
            n -= chunk;
        }
        return true;
    }

    bool seek(int64_t pos) {
        if (pos < 0 || pos > length_) return false;
        cursor_ = uint32_t(pos);
        return true;
    }
    uint32_t tell() const { return cursor_; }

private:
    bool refill() {
        if (cursor_ >= length_) return false;
        // The final 64 KiB fit in a single window, even for an unaligned file.
        const uint32_t capacity = sizeof(buffer_);
        const uint32_t base = std::min(cursor_, length_ > capacity ? length_ - capacity : 0u);
        const uint32_t want = std::min(capacity, length_ - base);
        if (std::fseek(file_, long(base + start_), SEEK_SET)) return false;
        offset_ = base;
        count_ = std::fread(buffer_, 1, want, file_);
        // MV/MZ encryption only modifies payload bytes 0..15. Each refill
        // starts from file data, including after seeking back to the start.
        if (start_ && base < 16) {
            for (uint32_t i = 0; i < std::min(16u - base, count_); ++i)
                buffer_[i] ^= key_[base + i];
        }
        return cursor_ - offset_ < count_;
    }

    FILE *file_;
    const uint32_t length_, start_;
    uint32_t cursor_ = 0, offset_ = 0, count_ = 0;
    uint8_t key_[16]{};
    uint8_t buffer_[65536];
};
