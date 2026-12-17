#pragma once
// Media handed to virtual devices are regular files. No device descriptor
// or filesystem control node may become a disk, ISO, template or sidecar.
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/vfs.h>
#include <sys/syscall.h>
#endif

namespace reverse_windows::host_media {
inline bool regular(int fd,struct stat& st) noexcept {
    if (::fstat(fd,&st)<0) return false;
    if (!S_ISREG(st.st_mode) || st.st_size<0) {errno=EINVAL;return false;}
#if defined(__linux__)
    // Procfs, sysfs, debugfs, tracefs, configfs, securityfs, devpts and
    // binderfs can present kernel interfaces with regular-file mode bits.
    struct statfs fs{};
    if (::fstatfs(fd,&fs)<0) return false;
    switch (static_cast<std::uint32_t>(fs.f_type)) {
        case 0x9fa0U: case 0x62656572U: case 0x64626720U: case 0x74726163U:
        case 0x62656570U: case 0x73636673U: case 0x1cd1U: case 0x6c6f6f70U:
            errno=EINVAL;return false;
    }
#endif
    return true;
}

inline bool readonly_source(int fd,struct stat& st) noexcept {
    const int flags=::fcntl(fd,F_GETFL);
    if (flags<0 || (flags&O_ACCMODE)!=O_RDONLY) return false;
#ifdef O_PATH
    if (flags&O_PATH) return false;
#endif
    return regular(fd,st) && st.st_size>0;
}

inline bool replaceable(const char* name) noexcept {
    struct stat st{};
    if (::lstat(name,&st)<0) return errno==ENOENT;
    if (S_ISREG(st.st_mode)) return true;
    errno=EINVAL;return false;
}

inline int open_existing(const char* name, int mode) noexcept {
    if(mode!=O_RDONLY && mode!=O_RDWR){errno=EINVAL;return -1;}
    struct stat original{};
#if defined(__linux__) && defined(O_PATH)
    // The first handle pins a name only. Re-open that exact verified inode,
    // never the caller's potentially replaced path. No reads through O_PATH.
    const int pin=::open(name,O_PATH|O_NOFOLLOW|O_CLOEXEC);
    if(pin<0)return -1;
    int fd=-1;
    if(regular(pin,original)) {
        char own[64];
        const int len=std::snprintf(own,sizeof own,"/proc/self/fd/%d",pin);
        if(len>0 && std::size_t(len)<sizeof own)
            fd=::open(own,mode|O_NONBLOCK|O_CLOEXEC);
        else errno=EINVAL;
    }
    const int err=errno;
    ::close(pin);
    if(fd<0){errno=err;return -1;}
#else
    if (::lstat(name,&original)<0) return -1;
    if (!S_ISREG(original.st_mode)){errno=EINVAL;return -1;}
    const int fd=::open(name,mode|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if(fd<0)return -1;
#endif
    struct stat actual{};
    if(regular(fd,actual) && original.st_dev==actual.st_dev && original.st_ino==actual.st_ino)return fd;
    ::close(fd);errno=EINVAL;return -1;
}

// Command-line ISO and RISO readers share the Android file-only policy.
class ImageFile final {
public:
    explicit ImageFile(const std::string& name) {
        fd_=open_existing(name.c_str(),O_RDONLY);
        struct stat st{};
        if(fd_<0 || !readonly_source(fd_,st)) {
            if(fd_>=0) ::close(fd_);
            throw std::runtime_error("Expected a nonempty regular ISO or RISO file");
        }
        bytes_=static_cast<std::uint64_t>(st.st_size);
    }
    ~ImageFile() { ::close(fd_); }
    ImageFile(const ImageFile&)=delete;
    ImageFile& operator=(const ImageFile&)=delete;
    std::uint64_t size() const noexcept { return bytes_; }
    bool read(std::uint64_t offset,std::uint8_t* out,std::size_t count) const noexcept {
        if(offset>bytes_ || count>bytes_-offset || (count && !out))return false;
        while(count) {
            const ssize_t n=::pread(fd_,out,count,static_cast<off_t>(offset));
            if(n<0 && errno==EINTR) continue;
            if(n<=0) return false;
            offset+=n;out+=n;count-=static_cast<std::size_t>(n);
        }
        return true;
    }
private:
    int fd_;
    std::uint64_t bytes_;
};

inline int open_lock(const char* name) noexcept {
    int fd=open_existing(name,O_RDWR);
    if(fd>=0 || errno!=ENOENT)return fd;
    fd=::open(name,O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd<0) return errno==EEXIST?open_existing(name,O_RDWR):-1;
    struct stat st{};
    if(regular(fd,st))return fd;
    ::close(fd);errno=EINVAL;return -1;
}

// Request bytes from the operating system. Never expose an RNG device to
// guest code and never substitute predictable or uninitialized bytes.
inline bool os_random(void* data,std::size_t bytes) noexcept {
#if defined(__linux__) && defined(SYS_getrandom)
    auto* p=static_cast<unsigned char*>(data);
    while(bytes) {
        const long n=::syscall(SYS_getrandom,p,bytes,0u);
        if(n<0 && errno==EINTR)continue;
        if(n<=0)return false;
        bytes-=std::size_t(n);p+=n;
    }
    return true;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__)
    auto* p=static_cast<unsigned char*>(data);
    while(bytes) {
        const auto n=bytes>256?256:bytes;
        if(::getentropy(p,n))return false;
        p+=n;bytes-=n;
    }
    return true;
#else
    (void)data;(void)bytes;return false;
#endif
}
} // namespace reverse_windows::host_media
