#ifndef DAPENGIME_IME_FILEMAP_H
#define DAPENGIME_IME_FILEMAP_H

/* 只读文件映射的唯一平台适配层。
 *
 * 运行时词典（base.fst / keys.bin / candidates.bin / abbrev.bin / ...）和
 * 用户词库快照都按 mmap（Windows 上是 CreateFileMapping + MapViewOfFile）
 * 只读加载。以前每个表各写一份 #ifdef _WIN32 的打开与解除映射代码
 * （ime_core.cpp 里五处、ime_fst.cpp、ime_user_trie.cpp），改一处容易漏一处。
 * 这里统一收口：
 *
 *   ime::MappedFile   RAII：Open() 打开即映射，析构 / Close() 自动解除；
 *                     失败时给出 MapError 原因，调用方按需转成错误文案。
 *   ime::UnmapFile    给仍保存裸指针的旧代码用（FstReader 成员等）。
 *
 * 平台差异只存在于本文件，其它 .cpp 不再直接包含 <sys/mman.h> 或 <windows.h>
 * 来做文件映射。头文件内联实现，不引入新的编译单元，各平台构建脚本无需改动。 */

#include <cstddef>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace ime {

enum class MapError {
    kOk = 0,
    kOpenFailed,  /* 文件不存在 / 无法打开 */
    kEmpty,       /* 空文件（或 fstat 失败），无法建立映射 */
    kMapFailed,   /* mmap / CreateFileMapping / MapViewOfFile 失败 */
};

inline const char* MapErrorText(MapError e) {
    switch (e) {
        case MapError::kOk: return "";
        case MapError::kOpenFailed: return "无法打开文件";
        case MapError::kEmpty: return "文件为空";
        case MapError::kMapFailed: return "内存映射失败";
    }
    return "";
}

/* 解除一块由 MappedFile 建立 / 交出的只读映射；nullptr 安全。 */
inline void UnmapFile(const void* data, size_t size) {
    if (!data) return;
#if defined(_WIN32)
    (void)size;
    UnmapViewOfFile(data);
#else
    ::munmap(const_cast<void*>(data), size);
#endif
}

class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile() { Close(); }

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& other) noexcept
        : data_(other.data_), size_(other.size_) {
        other.data_ = nullptr;
        other.size_ = 0;
    }
    MappedFile& operator=(MappedFile&& other) noexcept {
        if (this != &other) {
            Close();
            data_ = other.data_;
            size_ = other.size_;
            other.data_ = nullptr;
            other.size_ = 0;
        }
        return *this;
    }

    /* 只读映射 path；失败返回 false 并通过 *err（可为 nullptr）给出原因。
       重复调用会先解除上一次映射。 */
    bool Open(const char* path, MapError* err = nullptr) {
        Close();
        if (err) *err = MapError::kOk;
        if (!path) {
            if (err) *err = MapError::kOpenFailed;
            return false;
        }
#if defined(_WIN32)
        HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            if (err) *err = MapError::kOpenFailed;
            return false;
        }
        LARGE_INTEGER sz;
        if (!GetFileSizeEx(file, &sz) || sz.QuadPart <= 0) {
            CloseHandle(file);
            if (err) *err = MapError::kEmpty;
            return false;
        }
        HANDLE map = CreateFileMappingA(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(file);
        if (!map) {
            if (err) *err = MapError::kMapFailed;
            return false;
        }
        void* base = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(map);
        if (!base) {
            if (err) *err = MapError::kMapFailed;
            return false;
        }
        data_ = base;
        size_ = (size_t)sz.QuadPart;
#else
        int fd = ::open(path, O_RDONLY);
        if (fd < 0) {
            if (err) *err = MapError::kOpenFailed;
            return false;
        }
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size <= 0) {
            ::close(fd);
            if (err) *err = MapError::kEmpty;
            return false;
        }
        const size_t size = (size_t)st.st_size;
        void* base = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
        ::close(fd);
        if (base == MAP_FAILED) {
            if (err) *err = MapError::kMapFailed;
            return false;
        }
        data_ = base;
        size_ = size;
#endif
        return true;
    }

    void Close() {
        if (data_) UnmapFile(data_, size_);
        data_ = nullptr;
        size_ = 0;
    }

    /* 交出所有权：返回数据指针并把 out_size 写成字节数，对象自身清空、不再
       负责解除映射。调用方随后必须用 UnmapFile(ptr, size) 释放
       （例如 FstReader 把映射存进成员，生命周期跨函数）。 */
    const void* Release(size_t* out_size = nullptr) {
        const void* p = data_;
        if (out_size) *out_size = size_;
        data_ = nullptr;
        size_ = 0;
        return p;
    }

    const void* data() const { return data_; }
    size_t size() const { return size_; }
    bool valid() const { return data_ != nullptr; }

private:
    const void* data_ = nullptr;
    size_t size_ = 0;
};

}  // namespace ime

#endif /* DAPENGIME_IME_FILEMAP_H */
