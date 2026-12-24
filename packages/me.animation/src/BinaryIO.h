#pragma once
// Little helpers for the package's binary files (.skel, .anim).
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "me/animation/AnimMath.h"
#include "me/core/VirtualFiles.h"

namespace me::anim {

class Writer {
public:
    void raw(const void* p, size_t n) {
        const auto* b = static_cast<const uint8_t*>(p);
        data_.insert(data_.end(), b, b + n);
    }
    void u8(uint8_t v) { raw(&v, 1); }
    void u16(uint16_t v) { raw(&v, 2); }
    void u32(uint32_t v) { raw(&v, 4); }
    void i32(int32_t v) { raw(&v, 4); }
    void u64(uint64_t v) { raw(&v, 8); }
    void f32(float v) { raw(&v, 4); }
    void vec3(Vec3 v) { raw(&v, 12); }
    void quat(Quat q) { raw(&q, 16); }
    void transform(const BoneTransform& t) {
        vec3(t.translation);
        quat(t.rotation);
        vec3(t.scale);
    }
    void str(const std::string& s) {
        u32(static_cast<uint32_t>(s.size()));
        raw(s.data(), s.size());
    }
    size_t size() const { return data_.size(); }
    void patchU64(size_t at, uint64_t v) { std::memcpy(data_.data() + at, &v, 8); }
    bool save(const std::filesystem::path& path, std::string* error) const {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (out) out.write(reinterpret_cast<const char*>(data_.data()), static_cast<std::streamsize>(data_.size()));
        if (!out) {
            if (error) *error = "cannot write " + path.string();
            return false;
        }
        return true;
    }

private:
    std::vector<uint8_t> data_;
};

class Reader {
public:
    // limit: read at most this many bytes (0 = the whole file)
    bool load(const std::filesystem::path& path, std::string* error, size_t limit = 0) {
        // vfs: loose files or a game build's content package
        auto in = vfs::open(path);
        if (!in) {
            if (error) *error = "cannot open " + path.string();
            return false;
        }
        size_t size = static_cast<size_t>(in->size());
        if (limit && size > limit) size = limit;
        data_.resize(size);
        pos_ = 0;
        ok_ = in->read(0, data_.data(), size) == size;
        return true;
    }
    bool ok() const { return ok_; }
    size_t position() const { return pos_; }
    size_t remaining() const { return data_.size() - pos_; }
    void seek(size_t p) {
        if (p > data_.size()) ok_ = false;
        else pos_ = p;
    }
    void raw(void* p, size_t n) {
        if (n == 0) return;  // `p` of an empty vector is null, which memcpy must not get
        if (!ok_ || n > data_.size() - pos_) {
            ok_ = false;
            std::memset(p, 0, n);
            return;
        }
        std::memcpy(p, data_.data() + pos_, n);
        pos_ += n;
    }
    template <class T>
    T get() {
        T v{};
        raw(&v, sizeof(T));
        return v;
    }
    uint8_t u8() { return get<uint8_t>(); }
    uint16_t u16() { return get<uint16_t>(); }
    uint32_t u32() { return get<uint32_t>(); }
    bool u32(uint32_t& v) {
        v = u32();
        return ok_;
    }
    int32_t i32() { return get<int32_t>(); }
    uint64_t u64() { return get<uint64_t>(); }
    float f32() { return get<float>(); }
    Vec3 vec3() { return get<Vec3>(); }
    Quat quat() { return get<Quat>(); }
    BoneTransform transform() {
        BoneTransform t;
        t.translation = vec3();
        t.rotation = quat();
        t.scale = vec3();
        return t;
    }
    std::string str() {
        const uint32_t n = u32();
        if (!ok_ || n > 4096 || pos_ + n > data_.size()) {
            ok_ = false;
            return {};
        }
        std::string s(reinterpret_cast<const char*>(data_.data() + pos_), n);
        pos_ += n;
        return s;
    }
    bool fail(const char* what, const std::filesystem::path& path, std::string* error) const {
        if (error) *error = what + path.string();
        return false;
    }

private:
    std::vector<uint8_t> data_;
    size_t pos_ = 0;
    bool ok_ = false;
};

}  // namespace me::anim
