/** Holoneon encrypted credential vault. No legacy or plaintext fallback. */
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace HoloneonVault
{
using Bytes = std::vector<unsigned char>;
using Key = std::array<unsigned char, 32>;

inline std::filesystem::path pathFromUtf8(const std::string& path)
{
    return std::filesystem::path(
        std::u8string(path.begin(), path.end()));
}

// Backend implementations must keep the key secret. Only the opaque
// descriptor is written to the vault file.
class KeyStore
{
public:
    virtual ~KeyStore() = default;
    virtual bool protect(const Key& key, Bytes& descriptor) = 0;
    virtual bool unprotect(const Bytes& descriptor, Key& key) = 0;
};

std::shared_ptr<KeyStore> platformKeyStore();

// A single writer owns a vault for its lifetime. A failed read, failed
// key-store operation or failed write disables persistence for that instance.
class Vault
{
public:
    explicit Vault(std::shared_ptr<KeyStore> backend = {});
    ~Vault();
    Vault(const Vault&) = delete;
    Vault& operator=(const Vault&) = delete;

    static bool reset(const std::filesystem::path& path);
    bool open(const std::filesystem::path& path, std::string& plaintext);
    bool save(const std::string& plaintext);
    void disable();
    bool writable() const { return mWritable; }
    const std::string& error() const { return mError; }

private:
    bool fail(const char* message);
    struct Lock;
    std::unique_ptr<Lock> mLock;
    std::shared_ptr<KeyStore> mBackend;
    std::filesystem::path mPath;
    Key mKey{};
    Bytes mDescriptor;
    bool mWritable = false;
    std::string mError;
};
}
