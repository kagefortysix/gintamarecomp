// SPDX-FileCopyrightText: Copyright 2026 gintamarecomp contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// Self-contained PS4 fPKG (CNT + Outer XTS PFS + optional PFSC + Inner PFS) installer.
// Uses only open-source zero-passcode key derivation via OpenSSL libcrypto and miniz (zero Sony keys).
#include "ps4_pkg_installer.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <miniz.h>

#ifdef BB_TROPHY_DECRYPT
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kPfsMagic = 0x01332A0Bu; // 20130315
constexpr uint32_t kPfscMagic = 0x43534650u; // "PFSC"
constexpr uint32_t kXtsSectorSize = 0x1000u;
constexpr uint32_t kPfsInodeContiguous = 0x10u;
constexpr uint32_t kInodeSizeUnsigned = 0xA8u; // 168 bytes (dinodeD32)
constexpr uint32_t kInodeSizeSigned = 0x2C8u;  // 712 bytes (dinodeS32)
constexpr size_t kInodeDirectOff = 0x64u;
constexpr int kDirectBlocks = 12;
constexpr int kIndirectBlocks = 5;
constexpr uint64_t kMaxSysEntrySize = 128ull * 1024ull * 1024ull; // 128 MiB cap for sce_sys metadata entries

uint16_t RdLe16(const uint8_t* p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}
uint32_t RdLe32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint64_t RdLe64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
uint32_t RdBe32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
uint64_t RdBe64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

struct PkgEntry {
    uint32_t id = 0;
    uint32_t fn_off = 0;
    uint32_t flags1 = 0;
    uint32_t flags2 = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    uint8_t raw_desc[32] = {};
    std::string name;
};

struct RandomAccessFile {
    FILE* f = nullptr;
    uint64_t file_size = 0;

    ~RandomAccessFile() {
        if (f) std::fclose(f);
    }

    bool Open(const fs::path& p, std::string& err) {
        std::error_code ec;
        file_size = fs::file_size(p, ec);
        if (ec) {
            err = "Cannot stat PKG file: " + ec.message();
            return false;
        }
#ifdef _WIN32
        f = _wfopen(p.c_str(), L"rb");
#else
        f = std::fopen(p.c_str(), "rb");
#endif
        if (!f) {
            err = "Failed to open PKG file for reading.";
            return false;
        }
        return true;
    }

    bool ReadAt(uint64_t off, void* dst, size_t len) const {
        if (!f) return false;
        if (len == 0) return true;
        if (off > file_size || len > file_size - off) return false;
#ifdef _WIN32
        if (_fseeki64(f, static_cast<int64_t>(off), SEEK_SET) != 0) return false;
#else
        if (fseeko(f, static_cast<off_t>(off), SEEK_SET) != 0) return false;
#endif
        return std::fread(dst, 1, len, f) == len;
    }
};

bool ParseParamSfoBytes(const std::vector<uint8_t>& data, Ps4PkgInfo& out) {
    if (data.size() < 20) return false;
    if (data[0] != 0x00 || data[1] != 'P' || data[2] != 'S' || data[3] != 'F') return false;
    const uint32_t keys_off = RdLe32(data.data() + 8);
    const uint32_t vals_off = RdLe32(data.data() + 12);
    const uint32_t count = RdLe32(data.data() + 16);
    if (count > 256 || 20u + uint64_t(count) * 16u > data.size()) return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* ent = data.data() + 20u + size_t(i) * 16u;
        const uint16_t k_off = RdLe16(ent + 0);
        const uint16_t fmt = RdLe16(ent + 2);
        const uint32_t len = RdLe32(ent + 4);
        const uint32_t v_off = RdLe32(ent + 12);
        if (uint64_t(keys_off) + k_off >= data.size()) continue;
        if (uint64_t(vals_off) + v_off + len > data.size()) continue;
        const char* kptr = reinterpret_cast<const char*>(data.data() + keys_off + k_off);
        const size_t kmax = data.size() - (keys_off + k_off);
        const char* knul = static_cast<const char*>(std::memchr(kptr, '\0', kmax));
        if (!knul) continue;
        std::string key(kptr, size_t(knul - kptr));
        if (fmt == 0x0204 || fmt == 0x0004) {
            std::string val(reinterpret_cast<const char*>(data.data() + vals_off + v_off), len);
            while (!val.empty() && val.back() == '\0') val.pop_back();
            if (key == "TITLE_ID") out.title_id = val;
            else if (key == "TITLE") out.title = val;
            else if (key == "APP_VER") out.app_ver = val;
            else if (key == "CATEGORY") out.category = val;
        }
    }
    return !out.title_id.empty();
}

bool IsSafeRelPath(const std::string& rel) {
    if (rel.empty() || rel[0] == '/' || rel[0] == '\\') return false;
    size_t i = 0;
    while (i < rel.size()) {
        size_t next = rel.find_first_of("/\\", i);
        std::string seg = (next == std::string::npos) ? rel.substr(i) : rel.substr(i, next - i);
        if (seg.empty() || seg == "." || seg == ".." || seg == ".gintama_pkg_stage" ||
            seg.find(':') != std::string::npos) {
            return false;
        }
        if (next == std::string::npos) break;
        i = next + 1;
    }
    return true;
}

bool IsSafeEntryName(const std::string& nm) {
    if (nm.empty() || nm == "." || nm == ".." || nm == ".gintama_pkg_stage") return false;
    for (char c : nm) {
        if (c == '/' || c == '\\' || c == '\0' || c == ':') return false;
    }
    return true;
}

bool VerifyNoSymlinkPath(const fs::path& base, const fs::path& rel, std::string& err) {
    std::error_code ec;
    fs::file_status bst = fs::symlink_status(base, ec);
    if (!ec && fs::is_symlink(bst)) {
        err = "Refusing to extract into a symlink destination: " + base.string();
        return false;
    }
    fs::path cur = base;
    for (const auto& part : rel) {
        if (part.empty() || part == ".") continue;
        cur /= part;
        fs::file_status st = fs::symlink_status(cur, ec);
        if (ec) continue; // Does not exist yet
        if (fs::is_symlink(st)) {
            err = "Refusing to extract through symlink: " + cur.string();
            return false;
        }
    }
    return true;
}

bool CreateConfinedDirectories(const fs::path& base, const fs::path& rel, std::string& err) {
    std::error_code ec;
    fs::file_status bst = fs::symlink_status(base, ec);
    if (!ec && fs::is_symlink(bst)) {
        err = "Refusing to extract into a symlink destination: " + base.string();
        return false;
    }
    fs::path cur = base;
    for (const auto& part : rel) {
        if (part.empty() || part == ".") continue;
        cur /= part;
        fs::file_status st = fs::symlink_status(cur, ec);
        if (!ec && fs::exists(st)) {
            if (fs::is_symlink(st)) {
                err = "Refusing to extract through symlink directory: " + cur.string();
                return false;
            }
            if (!fs::is_directory(st)) {
                err = "Expected directory but found non-directory: " + cur.string();
                return false;
            }
            continue;
        }
        ec.clear();
        fs::create_directory(cur, ec);
        if (ec) {
            err = "Failed to create directory " + cur.string() + ": " + ec.message();
            return false;
        }
    }
    return true;
}

const char* FixedSysEntryName(uint32_t id) {
    switch (id) {
        case 0x0400u: return "license.dat";
        case 0x0401u: return "license.info";
        case 0x0402u: return "nptitle.dat";
        case 0x0403u: return "npbind.dat";
        case 0x0404u: return "selfinfo.dat";
        case 0x0406u: return "imageinfo.dat";
        case 0x0407u: return "target-deltainfo.dat";
        case 0x0408u: return "origin-deltainfo.dat";
        case 0x0409u: return "psreserved.dat";
        default: return nullptr;
    }
}

bool ParsePkgHeaderAndEntries(const RandomAccessFile& file, Ps4PkgInfo& info,
                              std::vector<PkgEntry>& entries, std::string& err) {
    if (file.file_size < 0x500) {
        err = "File is too small to be a PS4 PKG.";
        return false;
    }
    uint8_t hdr[0x500];
    if (!file.ReadAt(0, hdr, sizeof(hdr))) {
        err = "Failed to read PKG header.";
        return false;
    }
    if (hdr[0] != 0x7F || hdr[1] != 'C' || hdr[2] != 'N' || hdr[3] != 'T') {
        err = "Invalid PKG magic (expected 0x7F 'CNT').";
        return false;
    }

    const uint32_t entry_count = RdBe32(hdr + 0x10);
    const uint32_t table_off = RdBe32(hdr + 0x18);
    if (entry_count == 0 || entry_count > 4096 ||
        uint64_t(table_off) + uint64_t(entry_count) * 32ull > file.file_size) {
        err = "Invalid PKG entry table bounds.";
        return false;
    }

    char cid_buf[37] = {};
    std::memcpy(cid_buf, hdr + 0x40, 36);
    info.content_id = cid_buf;
    info.pfs_offset = RdBe64(hdr + 0x410);
    info.pfs_size = RdBe64(hdr + 0x418);
    info.pkg_size = file.file_size;

    if (info.pfs_offset > file.file_size || info.pfs_size > file.file_size - info.pfs_offset) {
        err = "Invalid PFS image bounds in PKG header.";
        return false;
    }

    std::vector<uint8_t> tbl(size_t(entry_count) * 32u);
    if (!file.ReadAt(table_off, tbl.data(), tbl.size())) {
        err = "Failed to read PKG entry table.";
        return false;
    }

    entries.clear();
    entries.reserve(entry_count);
    std::vector<uint8_t> names_blob;
    std::vector<uint8_t> sfo_blob;

    for (uint32_t i = 0; i < entry_count; ++i) {
        const uint8_t* raw = tbl.data() + size_t(i) * 32u;
        PkgEntry e;
        std::memcpy(e.raw_desc, raw, 32);
        e.id = RdBe32(raw + 0);
        e.fn_off = RdBe32(raw + 4);
        e.flags1 = RdBe32(raw + 8);
        e.flags2 = RdBe32(raw + 12);
        e.offset = RdBe32(raw + 16);
        e.size = RdBe32(raw + 20);
        if (e.id == 0x0200u && e.size > 0 && e.size <= 1024u * 1024u) {
            names_blob.resize(e.size);
            if (!file.ReadAt(e.offset, names_blob.data(), e.size)) names_blob.clear();
        } else if (e.id == 0x1000u && e.size > 0 && e.size <= 1024u * 1024u) {
            sfo_blob.resize(e.size);
            if (!file.ReadAt(e.offset, sfo_blob.data(), e.size)) sfo_blob.clear();
        }
        entries.push_back(std::move(e));
    }

    for (auto& e : entries) {
        if (e.id >= 0x1000u && e.fn_off < names_blob.size()) {
            const char* p = reinterpret_cast<const char*>(names_blob.data() + e.fn_off);
            const size_t maxn = names_blob.size() - e.fn_off;
            const char* nul = static_cast<const char*>(std::memchr(p, '\0', maxn));
            if (nul) e.name.assign(p, size_t(nul - p));
        } else if (const char* fixed = FixedSysEntryName(e.id)) {
            e.name = fixed;
        }
    }

    if (!sfo_blob.empty()) {
        ParseParamSfoBytes(sfo_blob, info);
    }
    if (info.title_id.empty() && info.content_id.size() >= 16) {
        // Fallback: extract CUSAxxxxx from Content ID (XX0000-CUSAxxxxx_00-...)
        info.title_id = info.content_id.substr(7, 9);
    }
    if (info.app_ver.empty()) info.app_ver = "01.00";
    if (info.category.empty()) info.category = "gd";
    info.valid = !info.title_id.empty();
    return info.valid;
}

#ifdef BB_TROPHY_DECRYPT

// Standard zero-passcode fPKG key derivation (pure SHA-256, zero Sony keys):
// SHA256(SHA256(be32(index)) || SHA256(content_id[48]) || passcode[32])
void ComputeFpkgKey(const std::string& content_id, const std::string& passcode,
                    uint32_t index, uint8_t out[32]) {
    uint8_t idx_be[4] = {
        uint8_t((index >> 24) & 0xFFu),
        uint8_t((index >> 16) & 0xFFu),
        uint8_t((index >> 8) & 0xFFu),
        uint8_t(index & 0xFFu),
    };
    uint8_t cid48[48] = {};
    std::memcpy(cid48, content_id.data(), std::min<size_t>(content_id.size(), 36));
    uint8_t pass32[32] = {};
    std::memcpy(pass32, passcode.data(), std::min<size_t>(passcode.size(), 32));

    uint8_t buf[96];
    SHA256(idx_be, 4, buf);
    SHA256(cid48, 48, buf + 32);
    std::memcpy(buf + 64, pass32, 32);
    SHA256(buf, 96, out);
}

void DeriveXtsKeys(const uint8_t ekpfs[32], const uint8_t seed[16], uint8_t xts_key[32]) {
    uint8_t msg[20];
    msg[0] = 1; msg[1] = 0; msg[2] = 0; msg[3] = 0; // le32(1)
    std::memcpy(msg + 4, seed, 16);
    uint8_t hmac_out[32] = {};
    unsigned int hlen = 32;
    HMAC(EVP_sha256(), ekpfs, 32, msg, 20, hmac_out, &hlen);
    // OpenSSL EVP_aes_128_xts expects data_key[0..15] || tweak_key[16..31].
    // PS4 HMAC output has tweak_key in [0..15] and data_key in [16..31].
    std::memcpy(xts_key, hmac_out + 16, 16);
    std::memcpy(xts_key + 16, hmac_out, 16);
}

bool DecryptPkgEntryAesCbc(const PkgEntry& e, const uint8_t dk3[32],
                           std::vector<uint8_t>& buf) {
    if (buf.empty()) return true;
    const size_t aligned = (buf.size() + 15u) & ~size_t(15u);
    buf.resize(aligned, 0);
    uint8_t key_in[64];
    std::memcpy(key_in, e.raw_desc, 32);
    std::memcpy(key_in + 32, dk3, 32);
    uint8_t hash[32];
    SHA256(key_in, 64, hash);
    // hash[0..15] = IV, hash[16..31] = AES-128-CBC key
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return false;
    int outl = 0;
    std::vector<uint8_t> plain(aligned);
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, hash + 16, hash) == 1 &&
              EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
              EVP_DecryptUpdate(ctx, plain.data(), &outl, buf.data(), int(aligned)) == 1;
    EVP_CIPHER_CTX_free(ctx);
    if (!ok) return false;
    plain.resize(e.size);
    buf.swap(plain);
    return true;
}

// Abstract byte-addressable reader (Outer XTS PFS -> pfs_image.dat -> optional PFSC -> Inner PFS).
struct ByteReader {
    virtual ~ByteReader() = default;
    virtual uint64_t Size() const = 0;
    virtual bool Read(uint64_t off, void* dst, size_t len) = 0;
};

struct OuterPfsReader final : ByteReader {
    const RandomAccessFile* pkg = nullptr;
    uint64_t pfs_offset = 0;
    uint64_t pfs_size = 0;
    bool encrypted = false;
    uint8_t xts_key[32] = {};
    EVP_CIPHER_CTX* ctx = nullptr;
    uint64_t cached_sec = UINT64_MAX;
    std::vector<uint8_t> sec_buf;
    std::vector<uint8_t> batch_buf;

    OuterPfsReader() : sec_buf(kXtsSectorSize), batch_buf(64u * 1024u) {
        ctx = EVP_CIPHER_CTX_new();
    }
    ~OuterPfsReader() override {
        if (ctx) EVP_CIPHER_CTX_free(ctx);
    }

    uint64_t Size() const override { return pfs_size; }

    bool DecryptSector(uint64_t sec_idx, const uint8_t* enc, uint8_t* dec) const {
        uint8_t iv[16] = {};
        std::memcpy(iv, &sec_idx, 8);
        int outl = 0;
        return ctx &&
               EVP_DecryptInit_ex(ctx, EVP_aes_128_xts(), nullptr, xts_key, iv) == 1 &&
               EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
               EVP_DecryptUpdate(ctx, dec, &outl, enc, int(kXtsSectorSize)) == 1;
    }

    bool Read(uint64_t off, void* dst, size_t len) override {
        if (len == 0) return true;
        if (off > pfs_size || len > pfs_size - off) return false;
        if (!encrypted) return pkg->ReadAt(pfs_offset + off, dst, len);

        uint8_t* out = static_cast<uint8_t*>(dst);
        while (len > 0) {
            if (off < 0x10000u) {
                // Header block 0 (0x0..0xFFFF) is unencrypted in PS4 outer PFS.
                const size_t chunk = std::min<size_t>(len, size_t(0x10000u - off));
                if (!pkg->ReadAt(pfs_offset + off, out, chunk)) return false;
                out += chunk;
                off += chunk;
                len -= chunk;
                continue;
            }
            const uint64_t sec_idx = off / kXtsSectorSize;
            const size_t sec_off = size_t(off % kXtsSectorSize);

            // Fast path: aligned multi-sector batch read (up to 64 KiB per fread).
            if (sec_off == 0 && len >= kXtsSectorSize) {
                const size_t max_secs = std::min<size_t>(len / kXtsSectorSize, batch_buf.size() / kXtsSectorSize);
                const size_t batch_bytes = max_secs * kXtsSectorSize;
                if (!pkg->ReadAt(pfs_offset + sec_idx * kXtsSectorSize, batch_buf.data(), batch_bytes)) {
                    return false;
                }
                for (size_t s = 0; s < max_secs; ++s) {
                    if (!DecryptSector(sec_idx + s, batch_buf.data() + s * kXtsSectorSize,
                                       out + s * kXtsSectorSize)) {
                        return false;
                    }
                }
                out += batch_bytes;
                off += batch_bytes;
                len -= batch_bytes;
                continue;
            }

            const size_t chunk = std::min<size_t>(len, kXtsSectorSize - sec_off);
            if (cached_sec != sec_idx) {
                uint8_t enc[kXtsSectorSize];
                if (!pkg->ReadAt(pfs_offset + sec_idx * kXtsSectorSize, enc, kXtsSectorSize)) return false;
                if (!DecryptSector(sec_idx, enc, sec_buf.data())) return false;
                cached_sec = sec_idx;
            }
            std::memcpy(out, sec_buf.data() + sec_off, chunk);
            out += chunk;
            off += chunk;
            len -= chunk;
        }
        return true;
    }
};

struct PfsSuperblock {
    uint16_t mode = 0;
    uint32_t blocksz = 0;
    uint64_t ndinode = 0;
    uint64_t ndblock = 0;
    uint64_t ndinodeblock = 0;
    uint64_t superroot_ino = 0;
    uint8_t seed[16] = {};

    bool IsSigned() const { return (mode & 0x1u) != 0; }
    bool IsEncrypted() const { return (mode & 0x4u) != 0; }
    uint32_t InodeSize() const { return IsSigned() ? kInodeSizeSigned : kInodeSizeUnsigned; }
    uint32_t BlockPtrStride() const { return IsSigned() ? 36u : 4u; }
    uint32_t BlockPtrOffset() const { return IsSigned() ? 32u : 0u; }
};

struct PfsInode {
    uint16_t mode = 0;
    uint16_t nlink = 0;
    uint32_t flags = 0;
    uint64_t size = 0;
    uint32_t blocks = 0;
    int32_t db[kDirectBlocks] = {};
    int32_t ib[kIndirectBlocks] = {};

    bool IsDir() const { return (mode & 0xF000u) == 0x4000u; }
    bool IsRegFile() const { return (mode & 0xF000u) == 0x8000u; }
    bool IsContiguous() const { return (flags & kPfsInodeContiguous) != 0; }
};

struct PfsFs {
    ByteReader* reader = nullptr;
    PfsSuperblock sb{};

    bool Init(ByteReader* r, std::string& err) {
        reader = r;
        uint8_t hdr[0x400];
        if (!reader->Read(0, hdr, sizeof(hdr))) {
            err = "Failed to read PFS superblock.";
            return false;
        }
        const uint64_t magic = RdLe64(hdr + 0x08);
        if (magic != kPfsMagic) {
            err = "Invalid PFS superblock magic.";
            return false;
        }
        sb.mode = RdLe16(hdr + 0x1C);
        sb.blocksz = RdLe32(hdr + 0x20);
        sb.ndinode = RdLe64(hdr + 0x30);
        sb.ndblock = RdLe64(hdr + 0x38);
        sb.ndinodeblock = RdLe64(hdr + 0x40);
        sb.superroot_ino = RdLe64(hdr + 0x48);
        std::memcpy(sb.seed, hdr + 0x370, 16);
        if (sb.blocksz == 0 || (sb.blocksz & (sb.blocksz - 1u)) != 0 || sb.blocksz > 4u * 1024u * 1024u) {
            err = "Invalid PFS block size.";
            return false;
        }
        return true;
    }

    bool ReadInode(uint32_t ino, PfsInode& out) const {
        if (ino >= sb.ndinode) return false;
        const uint32_t isz = sb.InodeSize();
        const uint32_t per_blk = sb.blocksz / isz;
        if (per_blk == 0) return false;
        const uint64_t blk_idx = 1ull + uint64_t(ino / per_blk);
        const uint64_t off = blk_idx * sb.blocksz + uint64_t(ino % per_blk) * isz;
        uint8_t raw[kInodeSizeSigned];
        if (!reader->Read(off, raw, isz)) return false;

        out.mode = RdLe16(raw + 0x00);
        out.nlink = RdLe16(raw + 0x02);
        out.flags = RdLe32(raw + 0x04);
        out.size = RdLe64(raw + 0x08);
        out.blocks = RdLe32(raw + 0x60);

        const uint32_t stride = sb.BlockPtrStride();
        const uint32_t ptr_off = sb.BlockPtrOffset();
        size_t pos = kInodeDirectOff;
        for (int i = 0; i < kDirectBlocks; ++i) {
            out.db[i] = static_cast<int32_t>(RdLe32(raw + pos + ptr_off));
            pos += stride;
        }
        for (int i = 0; i < kIndirectBlocks; ++i) {
            out.ib[i] = static_cast<int32_t>(RdLe32(raw + pos + ptr_off));
            pos += stride;
        }
        return true;
    }

    // Resolve logical block index `lbn` of `inode` to physical PFS block index (`<= 0` means sparse/unmapped).
    bool ResolveBlock(const PfsInode& inode, uint64_t lbn, int32_t& phys_blk) const {
        if (inode.IsContiguous()) {
            if (inode.db[0] <= 0) {
                phys_blk = 0;
                return true;
            }
            phys_blk = int32_t(uint64_t(inode.db[0]) + lbn);
            return true;
        }
        if (lbn < kDirectBlocks) {
            phys_blk = inode.db[lbn];
            return true;
        }
        const uint32_t stride = sb.BlockPtrStride();
        const uint32_t ptr_off = sb.BlockPtrOffset();
        const uint64_t ptrs_per_blk = sb.blocksz / stride;
        if (ptrs_per_blk == 0) return false;

        uint64_t rem = lbn - kDirectBlocks;
        if (rem < ptrs_per_blk) {
            // Single indirect (ib[0])
            if (inode.ib[0] <= 0) {
                phys_blk = 0;
                return true;
            }
            uint8_t entry[4];
            const uint64_t off = uint64_t(inode.ib[0]) * sb.blocksz + rem * stride + ptr_off;
            if (!reader->Read(off, entry, 4)) return false;
            phys_blk = static_cast<int32_t>(RdLe32(entry));
            return true;
        }
        rem -= ptrs_per_blk;
        if (rem < ptrs_per_blk * ptrs_per_blk) {
            // Double indirect (ib[1])
            if (inode.ib[1] <= 0) {
                phys_blk = 0;
                return true;
            }
            const uint64_t idx1 = rem / ptrs_per_blk;
            const uint64_t idx2 = rem % ptrs_per_blk;
            uint8_t e1[4], e2[4];
            if (!reader->Read(uint64_t(inode.ib[1]) * sb.blocksz + idx1 * stride + ptr_off, e1, 4)) return false;
            const int32_t blk1 = static_cast<int32_t>(RdLe32(e1));
            if (blk1 <= 0) {
                phys_blk = 0;
                return true;
            }
            if (!reader->Read(uint64_t(blk1) * sb.blocksz + idx2 * stride + ptr_off, e2, 4)) return false;
            phys_blk = static_cast<int32_t>(RdLe32(e2));
            return true;
        }
        return false;
    }

    bool ReadInodeData(const PfsInode& inode, uint64_t off, void* dst, size_t len) const {
        if (len == 0) return true;
        if (off > inode.size || len > inode.size - off) return false;
        uint8_t* out = static_cast<uint8_t*>(dst);
        while (len > 0) {
            const uint64_t lbn = off / sb.blocksz;
            const size_t boff = size_t(off % sb.blocksz);
            const size_t chunk = std::min<size_t>(len, size_t(sb.blocksz) - boff);
            int32_t pblk = 0;
            if (!ResolveBlock(inode, lbn, pblk)) return false;
            if (pblk <= 0) {
                std::memset(out, 0, chunk);
            } else {
                if (!reader->Read(uint64_t(pblk) * sb.blocksz + boff, out, chunk)) return false;
            }
            out += chunk;
            off += chunk;
            len -= chunk;
        }
        return true;
    }

    struct DirEntry {
        uint32_t ino = 0;
        uint32_t type = 0;
        std::string name;
    };

    bool ListDir(const PfsInode& dir_inode, std::vector<DirEntry>& out) const {
        out.clear();
        if (!dir_inode.IsDir()) return false;
        const uint64_t nblks = (dir_inode.size + sb.blocksz - 1u) / sb.blocksz;
        std::vector<uint8_t> blk(sb.blocksz);
        for (uint64_t b = 0; b < nblks; ++b) {
            const uint64_t off = b * sb.blocksz;
            const size_t to_read = size_t(std::min<uint64_t>(sb.blocksz, dir_inode.size - off));
            if (!ReadInodeData(dir_inode, off, blk.data(), to_read)) return false;
            size_t pos = 0;
            while (pos + 16 <= to_read) {
                const uint32_t ino = RdLe32(blk.data() + pos + 0);
                const uint32_t type = RdLe32(blk.data() + pos + 4);
                const uint32_t namelen = RdLe32(blk.data() + pos + 8);
                const uint32_t entsize = RdLe32(blk.data() + pos + 12);
                if (ino == 0 || entsize == 0 || pos + entsize > to_read) break;
                if (pos + 16 + namelen > to_read) break;
                std::string nm(reinterpret_cast<const char*>(blk.data() + pos + 16), namelen);
                if (type == 2 || type == 3) {
                    out.push_back({ino, type, std::move(nm)});
                }
                pos += entsize;
            }
        }
        return true;
    }
};

struct InodeByteReader final : ByteReader {
    const PfsFs* fs_ptr = nullptr;
    PfsInode inode{};
    uint64_t Size() const override { return inode.size; }
    bool Read(uint64_t off, void* dst, size_t len) override {
        return fs_ptr->ReadInodeData(inode, off, dst, len);
    }
};

// Transparent PFSC (compressed inner PFS) reader with single-block cache.
struct PfscByteReader final : ByteReader {
    ByteReader* backing = nullptr;
    uint32_t block_sz = 0;
    uint64_t data_size = 0;
    std::vector<uint64_t> block_offsets;
    uint64_t cached_blk = UINT64_MAX;
    std::vector<uint8_t> cache_buf;
    std::vector<uint8_t> comp_buf;

    bool Init(ByteReader* src, std::string& err) {
        backing = src;
        uint8_t hdr[0x30];
        if (!backing->Read(0, hdr, sizeof(hdr))) {
            err = "Failed to read PFSC header.";
            return false;
        }
        if (RdLe32(hdr + 0x00) != kPfscMagic) {
            err = "Invalid PFSC magic.";
            return false;
        }
        block_sz = RdLe32(hdr + 0x0C);
        const uint64_t table_off = RdLe64(hdr + 0x18);
        data_size = RdLe64(hdr + 0x28);
        if (block_sz == 0 || block_sz > 4u * 1024u * 1024u || data_size == 0) {
            err = "Invalid PFSC parameters.";
            return false;
        }
        const uint64_t num_blocks = (data_size + block_sz - 1u) / block_sz;
        if (num_blocks > 16ull * 1024ull * 1024ull ||
            table_off + (num_blocks + 1u) * 8u > backing->Size()) {
            err = "Invalid PFSC block offset table.";
            return false;
        }
        std::vector<uint8_t> raw_tbl(size_t((num_blocks + 1u) * 8u));
        if (!backing->Read(table_off, raw_tbl.data(), raw_tbl.size())) {
            err = "Failed to read PFSC block offset table.";
            return false;
        }
        block_offsets.resize(size_t(num_blocks + 1u));
        for (size_t i = 0; i < block_offsets.size(); ++i) {
            block_offsets[i] = RdLe64(raw_tbl.data() + i * 8u);
        }
        cache_buf.resize(block_sz);
        comp_buf.resize(block_sz);
        return true;
    }

    uint64_t Size() const override { return data_size; }

    bool LoadBlock(uint64_t blk_idx) {
        if (blk_idx == cached_blk) return true;
        if (blk_idx + 1u >= block_offsets.size()) return false;
        const uint64_t bstart = block_offsets[size_t(blk_idx)];
        const uint64_t bend = block_offsets[size_t(blk_idx + 1u)];
        if (bend < bstart || bend > backing->Size()) return false;
        const size_t csz = size_t(bend - bstart);
        if (csz == 0) {
            std::memset(cache_buf.data(), 0, block_sz);
        } else if (csz == block_sz) {
            if (!backing->Read(bstart, cache_buf.data(), block_sz)) return false;
        } else {
            if (csz > comp_buf.size()) comp_buf.resize(csz);
            if (!backing->Read(bstart, comp_buf.data(), csz)) return false;
            mz_ulong dest_len = block_sz;
            if (mz_uncompress(cache_buf.data(), &dest_len, comp_buf.data(), mz_ulong(csz)) != MZ_OK) {
                return false;
            }
            if (dest_len < block_sz) {
                std::memset(cache_buf.data() + dest_len, 0, block_sz - dest_len);
            }
        }
        cached_blk = blk_idx;
        return true;
    }

    bool Read(uint64_t off, void* dst, size_t len) override {
        if (len == 0) return true;
        if (off > data_size || len > data_size - off) return false;
        uint8_t* out = static_cast<uint8_t*>(dst);
        while (len > 0) {
            const uint64_t blk = off / block_sz;
            const size_t boff = size_t(off % block_sz);
            const size_t chunk = std::min<size_t>(len, size_t(block_sz) - boff);
            if (!LoadBlock(blk)) return false;
            std::memcpy(out, cache_buf.data() + boff, chunk);
            out += chunk;
            off += chunk;
            len -= chunk;
        }
        return true;
    }
};

struct PlannedFile {
    uint32_t ino = 0;
    uint64_t size = 0;
    std::string rel_path;
};

bool CollectInnerFiles(const PfsFs& inner, uint32_t dir_ino, const std::string& rel_prefix,
                       int depth, const std::atomic<bool>& cancel, std::vector<std::string>& dirs,
                       std::vector<PlannedFile>& files, uint64_t& total_bytes, std::string& err) {
    if (cancel.load(std::memory_order_relaxed)) {
        err = "Installation cancelled.";
        return false;
    }
    if (depth > 32) {
        err = "PFS directory nesting limit exceeded.";
        return false;
    }
    PfsInode dino;
    if (!inner.ReadInode(dir_ino, dino) || !dino.IsDir()) {
        err = "Failed to read inner PFS directory inode.";
        return false;
    }
    std::vector<PfsFs::DirEntry> ents;
    if (!inner.ListDir(dino, ents)) {
        err = "Failed to list inner PFS directory.";
        return false;
    }
    for (const auto& e : ents) {
        if (cancel.load(std::memory_order_relaxed)) {
            err = "Installation cancelled.";
            return false;
        }
        if (!IsSafeEntryName(e.name)) continue;
        std::string rel = rel_prefix.empty() ? e.name : (rel_prefix + "/" + e.name);
        if (e.type == 3) {
            dirs.push_back(rel);
            if (!CollectInnerFiles(inner, e.ino, rel, depth + 1, cancel, dirs, files, total_bytes, err)) return false;
        } else if (e.type == 2) {
            PfsInode fino;
            if (!inner.ReadInode(e.ino, fino) || !fino.IsRegFile()) continue;
            files.push_back({e.ino, fino.size, std::move(rel)});
            total_bytes += fino.size;
        }
    }
    return true;
}

#endif // BB_TROPHY_DECRYPT

} // namespace

Ps4PkgInfo InspectPs4Pkg(const fs::path& pkg_path, std::string& err) {
    Ps4PkgInfo info;
    RandomAccessFile file;
    if (!file.Open(pkg_path, err)) return info;
    std::vector<PkgEntry> entries;
    if (!ParsePkgHeaderAndEntries(file, info, entries, err)) return info;

#ifdef BB_TROPHY_DECRYPT
    // Quick verification: test whether zero-passcode fPKG derivation decrypts outer PFS block 1.
    if (info.pfs_size >= 0x20000u && info.content_id.size() == 36) {
        uint8_t pfs_hdr[0x400];
        if (file.ReadAt(info.pfs_offset, pfs_hdr, sizeof(pfs_hdr)) && RdLe64(pfs_hdr + 0x08) == kPfsMagic) {
            const uint16_t mode = RdLe16(pfs_hdr + 0x1C);
            if ((mode & 0x4u) == 0) {
                info.is_fpkg = true;
            } else {
                OuterPfsReader r;
                r.pkg = &file;
                r.pfs_offset = info.pfs_offset;
                r.pfs_size = info.pfs_size;
                r.encrypted = true;
                uint8_t ekpfs[32];
                ComputeFpkgKey(info.content_id, "00000000000000000000000000000000", 1, ekpfs);
                DeriveXtsKeys(ekpfs, pfs_hdr + 0x370, r.xts_key);
                PfsFs outer;
                std::string dummy;
                PfsInode root_ino;
                if (outer.Init(&r, dummy) && outer.ReadInode(uint32_t(outer.sb.superroot_ino), root_ino) &&
                    root_ino.IsDir()) {
                    info.is_fpkg = true;
                }
            }
        }
    }
#endif
    return info;
}

bool InstallPs4Pkg(const fs::path& pkg_path, const fs::path& dest_dir,
                   Ps4PkgProgress& progress, std::string& err, const std::string& passcode) {
#ifndef BB_TROPHY_DECRYPT
    (void)pkg_path; (void)dest_dir; (void)progress; (void)passcode;
    err = "OpenSSL libcrypto is not linked in this build; PKG installation is unavailable.";
    return false;
#else
    if (passcode.size() != 32) {
        err = "PKG passcode must be exactly 32 characters.";
        return false;
    }

    RandomAccessFile file;
    if (!file.Open(pkg_path, err)) return false;

    Ps4PkgInfo info;
    std::vector<PkgEntry> entries;
    if (!ParsePkgHeaderAndEntries(file, info, entries, err)) return false;
    if (info.content_id.size() != 36) {
        err = "Invalid Content ID length in PKG header.";
        return false;
    }

    // 1. Mount outer PFS using zero-passcode fPKG key derivation.
    uint8_t outer_hdr[0x400];
    if (!file.ReadAt(info.pfs_offset, outer_hdr, sizeof(outer_hdr)) ||
        RdLe64(outer_hdr + 0x08) != kPfsMagic) {
        err = "PKG does not contain a valid outer PFS superblock.";
        return false;
    }

    OuterPfsReader outer_reader;
    outer_reader.pkg = &file;
    outer_reader.pfs_offset = info.pfs_offset;
    outer_reader.pfs_size = info.pfs_size;
    outer_reader.encrypted = (RdLe16(outer_hdr + 0x1C) & 0x4u) != 0;

    uint8_t ekpfs[32];
    ComputeFpkgKey(info.content_id, passcode, 1, ekpfs);
    if (outer_reader.encrypted) {
        DeriveXtsKeys(ekpfs, outer_hdr + 0x370, outer_reader.xts_key);
    }

    PfsFs outer_fs;
    if (!outer_fs.Init(&outer_reader, err)) return false;

    PfsInode outer_root;
    if (!outer_fs.ReadInode(uint32_t(outer_fs.sb.superroot_ino), outer_root) || !outer_root.IsDir()) {
        err = "Cannot decrypt outer PFS (retail encrypted PKG or non-zero passcode is not supported).";
        return false;
    }

    std::vector<PfsFs::DirEntry> outer_ents;
    if (!outer_fs.ListDir(outer_root, outer_ents)) {
        err = "Failed to list outer PFS root.";
        return false;
    }
    uint32_t inner_img_ino = UINT32_MAX;
    uint32_t outer_uroot_ino = UINT32_MAX;
    for (const auto& e : outer_ents) {
        if (e.name == "pfs_image.dat") {
            inner_img_ino = e.ino;
            break;
        }
        if (e.name == "uroot" && e.type == 3) {
            outer_uroot_ino = e.ino;
        }
    }
    if (inner_img_ino == UINT32_MAX && outer_uroot_ino != UINT32_MAX) {
        PfsInode outer_uroot;
        std::vector<PfsFs::DirEntry> uroot_ents;
        if (outer_fs.ReadInode(outer_uroot_ino, outer_uroot) && outer_fs.ListDir(outer_uroot, uroot_ents)) {
            for (const auto& e : uroot_ents) {
                if (e.name == "pfs_image.dat") {
                    inner_img_ino = e.ino;
                    break;
                }
            }
        }
    }
    if (inner_img_ino == UINT32_MAX) {
        err = "Outer PFS does not contain pfs_image.dat.";
        return false;
    }

    InodeByteReader inner_raw;
    inner_raw.fs_ptr = &outer_fs;
    if (!outer_fs.ReadInode(inner_img_ino, inner_raw.inode) || !inner_raw.inode.IsRegFile()) {
        err = "Failed to read pfs_image.dat inode.";
        return false;
    }

    // 2. Detect PFSC compression vs raw inner PFS.
    uint8_t inner_magic[4] = {};
    if (!inner_raw.Read(0, inner_magic, 4)) {
        err = "Failed to read pfs_image.dat header.";
        return false;
    }
    PfscByteReader pfsc_reader;
    ByteReader* inner_stream = &inner_raw;
    if (RdLe32(inner_magic) == kPfscMagic) {
        if (!pfsc_reader.Init(&inner_raw, err)) return false;
        inner_stream = &pfsc_reader;
    }

    PfsFs inner_fs;
    if (!inner_fs.Init(inner_stream, err)) return false;

    PfsInode inner_sroot;
    if (!inner_fs.ReadInode(uint32_t(inner_fs.sb.superroot_ino), inner_sroot) || !inner_sroot.IsDir()) {
        err = "Failed to read inner PFS superroot.";
        return false;
    }
    std::vector<PfsFs::DirEntry> sroot_ents;
    if (!inner_fs.ListDir(inner_sroot, sroot_ents)) {
        err = "Failed to list inner PFS superroot.";
        return false;
    }
    uint32_t uroot_ino = UINT32_MAX;
    for (const auto& e : sroot_ents) {
        if (e.name == "uroot") {
            uroot_ino = e.ino;
            break;
        }
    }
    if (uroot_ino == UINT32_MAX) {
        err = "Inner PFS does not contain uroot directory.";
        return false;
    }

    // 3. Plan extraction: count total bytes and files for accurate progress bar.
    std::vector<std::string> dirs;
    std::vector<PlannedFile> files;
    uint64_t total_bytes = 0;
    if (!CollectInnerFiles(inner_fs, uroot_ino, "", 0, progress.cancel_requested, dirs, files, total_bytes, err)) {
        return false;
    }

    // Also include sce_sys/ entries from PKG entry table (fixed-ID 0x0400..0x0409 metadata such
    // as npbind.dat/nptitle.dat/license.dat plus named >= 0x1000 entries) with strict bounds checks.
    std::vector<const PkgEntry*> sys_entries;
    for (const auto& e : entries) {
        if (e.id >= 0x0400u && !e.name.empty() && IsSafeRelPath(e.name) && e.size > 0) {
            const bool is_enc = (e.flags1 & 0x80000000u) != 0;
            const uint64_t read_sz = is_enc ? ((uint64_t(e.size) + 15ull) & ~15ull) : uint64_t(e.size);
            if (read_sz > kMaxSysEntrySize || uint64_t(e.offset) > file.file_size ||
                read_sz > file.file_size - uint64_t(e.offset)) {
                err = "Invalid or out-of-bounds PKG metadata entry: sce_sys/" + e.name;
                return false;
            }
            sys_entries.push_back(&e);
            total_bytes += e.size;
        }
    }

    progress.done_bytes = 0;
    progress.total_bytes = total_bytes;
    progress.files_done = 0;
    progress.files_total = uint32_t(files.size() + sys_entries.size());

    // Ensure destination root exists and is not a symlink.
    std::error_code ec;
    fs::file_status dst_st = fs::symlink_status(dest_dir, ec);
    if (!ec && fs::is_symlink(dst_st)) {
        err = "Refusing to extract into a symlink destination folder.";
        return false;
    }
    if (ec || !fs::exists(dst_st)) {
        ec.clear();
        fs::create_directories(dest_dir, ec);
        if (ec) {
            err = "Failed to create destination folder: " + ec.message();
            return false;
        }
    } else if (!fs::is_directory(dst_st)) {
        err = "Destination path exists and is not a directory.";
        return false;
    }

    // Stage all extracted files inside a private subfolder on the same volume so existing files
    // in dest_dir remain completely untouched until every file is extracted, verified, and flushed.
    const fs::path stage_dir = dest_dir / ".gintama_pkg_stage";
    {
        fs::file_status stg_st = fs::symlink_status(stage_dir, ec);
        if (!ec && fs::is_symlink(stg_st)) {
            err = "Refusing to use symlinked staging path inside destination.";
            return false;
        }
        if (!ec && fs::exists(stg_st)) {
            fs::remove_all(stage_dir, ec);
        }
        ec.clear();
        fs::create_directory(stage_dir, ec);
        if (ec) {
            err = "Failed to create staging directory: " + ec.message();
            return false;
        }
    }
    auto CleanupStage = [&]() {
        std::error_code rm_ec;
        fs::remove_all(stage_dir, rm_ec);
    };

    if (!CreateConfinedDirectories(stage_dir, fs::path("sce_sys"), err)) {
        CleanupStage();
        return false;
    }

    std::vector<fs::path> staged_rel_files;
    std::unordered_set<std::string> staged_seen;
    staged_rel_files.reserve(sys_entries.size() + files.size());
    auto RecordStaged = [&](const fs::path& rel_p) {
        if (staged_seen.insert(rel_p.generic_string()).second) {
            staged_rel_files.push_back(rel_p);
        }
    };

    // 4. Extract sce_sys/ files into staging (deriving each encrypted entry's key index from flags2).
    for (const PkgEntry* e : sys_entries) {
        if (progress.cancel_requested.load(std::memory_order_relaxed)) {
            CleanupStage();
            err = "Installation cancelled.";
            return false;
        }
        const fs::path rel_p = fs::path("sce_sys") / fs::path(e->name);
        if (rel_p.has_parent_path() && !CreateConfinedDirectories(stage_dir, rel_p.parent_path(), err)) {
            CleanupStage();
            return false;
        }
        progress.SetCurrentFile("sce_sys/" + e->name);
        const fs::path out_path = stage_dir / rel_p;
        const bool is_enc = (e->flags1 & 0x80000000u) != 0;
        const size_t read_sz = is_enc ? ((size_t(e->size) + 15u) & ~size_t(15u)) : size_t(e->size);
        std::vector<uint8_t> buf(read_sz);
        if (!file.ReadAt(e->offset, buf.data(), read_sz)) {
            CleanupStage();
            err = "Failed to read PKG entry sce_sys/" + e->name;
            return false;
        }
        if (is_enc) {
            uint8_t dk[32];
            const uint32_t key_idx = (e->flags2 & 0xF000u) >> 12;
            ComputeFpkgKey(info.content_id, passcode, key_idx, dk);
            if (!DecryptPkgEntryAesCbc(*e, dk, buf)) {
                CleanupStage();
                err = "Failed to decrypt PKG entry sce_sys/" + e->name;
                return false;
            }
        }
        std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
        if (!out || !out.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(e->size))) {
            CleanupStage();
            err = "Failed to write sce_sys/" + e->name;
            return false;
        }
        out.flush();
        if (!out.good()) {
            CleanupStage();
            err = "Failed to flush sce_sys/" + e->name;
            return false;
        }
        RecordStaged(rel_p);
        progress.done_bytes.fetch_add(e->size, std::memory_order_relaxed);
        progress.files_done.fetch_add(1, std::memory_order_relaxed);
    }

    // 5. Create all inner PFS directories inside staging.
    for (const auto& rel_d : dirs) {
        if (progress.cancel_requested.load(std::memory_order_relaxed)) {
            CleanupStage();
            err = "Installation cancelled.";
            return false;
        }
        if (!CreateConfinedDirectories(stage_dir, fs::path(rel_d), err)) {
            CleanupStage();
            return false;
        }
    }

    // 6. Stream all inner PFS files into staging (512 KiB chunks for high throughput and responsive cancel).
    constexpr size_t kChunk = 512u * 1024u;
    std::vector<uint8_t> io_buf(kChunk);
    for (const auto& pf : files) {
        if (progress.cancel_requested.load(std::memory_order_relaxed)) {
            CleanupStage();
            err = "Installation cancelled.";
            return false;
        }
        progress.SetCurrentFile(pf.rel_path);
        PfsInode fino;
        if (!inner_fs.ReadInode(pf.ino, fino)) {
            CleanupStage();
            err = "Failed to read inode for " + pf.rel_path;
            return false;
        }
        const fs::path rel_p(pf.rel_path);
        if (rel_p.has_parent_path() && !CreateConfinedDirectories(stage_dir, rel_p.parent_path(), err)) {
            CleanupStage();
            return false;
        }
        const fs::path out_path = stage_dir / rel_p;
        std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            CleanupStage();
            err = "Failed to create staged output file: " + pf.rel_path;
            return false;
        }
        uint64_t pos = 0;
        while (pos < fino.size) {
            if (progress.cancel_requested.load(std::memory_order_relaxed)) {
                out.close();
                CleanupStage();
                err = "Installation cancelled.";
                return false;
            }
            const size_t n = size_t(std::min<uint64_t>(kChunk, fino.size - pos));
            if (!inner_fs.ReadInodeData(fino, pos, io_buf.data(), n)) {
                out.close();
                CleanupStage();
                err = "Failed to read PFS data for " + pf.rel_path;
                return false;
            }
            if (!out.write(reinterpret_cast<const char*>(io_buf.data()), std::streamsize(n))) {
                out.close();
                CleanupStage();
                err = "Disk write failed for " + pf.rel_path + " (check free disk space).";
                return false;
            }
            pos += n;
            progress.done_bytes.fetch_add(n, std::memory_order_relaxed);
        }
        out.flush();
        if (!out.good()) {
            out.close();
            CleanupStage();
            err = "Failed to flush output file: " + pf.rel_path;
            return false;
        }
        RecordStaged(rel_p);
        progress.files_done.fetch_add(1, std::memory_order_relaxed);
    }

    // 7. Pre-verify symlink confinement across all destination directories & target files before committing.
    progress.SetCurrentFile("Finalizing files...");
    if (!VerifyNoSymlinkPath(dest_dir, fs::path("sce_sys"), err)) {
        CleanupStage();
        return false;
    }
    for (const auto& rel_d : dirs) {
        if (!VerifyNoSymlinkPath(dest_dir, fs::path(rel_d), err)) {
            CleanupStage();
            return false;
        }
    }
    for (const auto& rel_p : staged_rel_files) {
        if (!VerifyNoSymlinkPath(dest_dir, rel_p, err)) {
            CleanupStage();
            return false;
        }
    }

    // 8. Commit staged files into dest_dir with rollback support so failed/cancelled updates
    //    never leave an existing game installation half-overwritten.
    const fs::path rollback_dir = stage_dir / ".rollback";
    ec.clear();
    fs::create_directory(rollback_dir, ec);
    if (ec) {
        CleanupStage();
        err = "Failed to prepare rollback directory: " + ec.message();
        return false;
    }

    std::vector<std::pair<fs::path, fs::path>> backed_up;
    std::vector<fs::path> newly_committed;
    auto Rollback = [&]() {
        std::error_code rb_ec;
        for (auto it = newly_committed.rbegin(); it != newly_committed.rend(); ++it) {
            fs::remove(*it, rb_ec);
        }
        for (auto it = backed_up.rbegin(); it != backed_up.rend(); ++it) {
            fs::remove(it->first, rb_ec);
            fs::rename(it->second, it->first, rb_ec);
        }
        CleanupStage();
    };

    if (!CreateConfinedDirectories(dest_dir, fs::path("sce_sys"), err)) {
        Rollback();
        return false;
    }
    for (const auto& rel_d : dirs) {
        if (progress.cancel_requested.load(std::memory_order_relaxed)) {
            Rollback();
            err = "Installation cancelled.";
            return false;
        }
        if (!CreateConfinedDirectories(dest_dir, fs::path(rel_d), err)) {
            Rollback();
            return false;
        }
    }

    for (const auto& rel_p : staged_rel_files) {
        if (progress.cancel_requested.load(std::memory_order_relaxed)) {
            Rollback();
            err = "Installation cancelled.";
            return false;
        }
        if (rel_p.has_parent_path() && !CreateConfinedDirectories(dest_dir, rel_p.parent_path(), err)) {
            Rollback();
            return false;
        }
        const fs::path src_file = stage_dir / rel_p;
        const fs::path dst_file = dest_dir / rel_p;

        ec.clear();
        fs::file_status cur_st = fs::symlink_status(dst_file, ec);
        const bool existed = !ec && fs::exists(cur_st);
        if (existed) {
            if (fs::is_symlink(cur_st) || fs::is_directory(cur_st)) {
                err = "Refusing to overwrite symlink or directory: " + dst_file.string();
                Rollback();
                return false;
            }
            const fs::path bak_file = rollback_dir / rel_p;
            if (rel_p.has_parent_path() && !CreateConfinedDirectories(rollback_dir, rel_p.parent_path(), err)) {
                Rollback();
                return false;
            }
            ec.clear();
            fs::rename(dst_file, bak_file, ec);
            if (ec) {
                err = "Failed to back up existing file before update: " + rel_p.string() + " (" + ec.message() + ")";
                Rollback();
                return false;
            }
            backed_up.emplace_back(dst_file, bak_file);
        }

        ec.clear();
        fs::rename(src_file, dst_file, ec);
        if (ec) {
            err = "Failed to commit extracted file: " + rel_p.string() + " (" + ec.message() + ")";
            Rollback();
            return false;
        }
        if (!existed) newly_committed.push_back(dst_file);
    }

    CleanupStage();
    progress.SetCurrentFile("Completed!");
    return true;
#endif
}
