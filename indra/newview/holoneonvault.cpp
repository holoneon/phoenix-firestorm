#include "holoneonvault.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <limits>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__linux__) && defined(HOLONEON_HAVE_LIBSECRET_HEADERS)
#include <libsecret/secret.h>
#include <dlfcn.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace HoloneonVault
{
namespace
{
constexpr std::array<unsigned char, 4> MAGIC{{'H', 'C', 'V', '1'}};
constexpr size_t NONCE_SIZE = 12;
constexpr size_t TAG_SIZE = 16;
constexpr size_t MAX_DESCRIPTOR = 65536;
constexpr size_t MAX_PLAINTEXT = 16 * 1024 * 1024;
constexpr size_t PREFIX = MAGIC.size() + 4 + NONCE_SIZE;
constexpr size_t MAX_FILE = PREFIX + MAX_DESCRIPTOR + MAX_PLAINTEXT + TAG_SIZE;

// Clean temporary plaintext and keys on every ordinary or exceptional exit.
struct Wipe
{
    void* ptr;
    size_t size;
    ~Wipe() { if (ptr && size) OPENSSL_cleanse(ptr, size); }
};

using Cipher = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

bool encrypt(const Key& key, const Bytes& description,
             const std::string& plain, Bytes& output)
{
    if (description.empty() || description.size() > MAX_DESCRIPTOR ||
        plain.size() > MAX_PLAINTEXT)
        return false;

    const auto dlen = static_cast<uint32_t>(description.size());
    const size_t header = PREFIX + dlen;
    output.resize(header + plain.size() + TAG_SIZE + EVP_MAX_BLOCK_LENGTH);
    std::copy(MAGIC.begin(), MAGIC.end(), output.begin());
    for (size_t i = 0; i < 4; ++i)
        output[4 + i] = static_cast<unsigned char>(dlen >> (24 - 8 * i));
    auto* nonce = output.data() + 8;
    if (RAND_bytes(nonce, NONCE_SIZE) != 1)
        return false;
    std::copy(description.begin(), description.end(), output.begin() + PREFIX);

    Cipher ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    int n = 0, total = 0, aad = 0;
    if (!ctx ||
        EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, NONCE_SIZE, nullptr) != 1 ||
        EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), nonce) != 1 ||
        EVP_EncryptUpdate(ctx.get(), nullptr, &aad, output.data(), static_cast<int>(header)) != 1 ||
        EVP_EncryptUpdate(ctx.get(), output.data() + header, &n,
                          reinterpret_cast<const unsigned char*>(plain.data()),
                          static_cast<int>(plain.size())) != 1)
        return false;
    total = n;
    if (EVP_EncryptFinal_ex(ctx.get(), output.data() + header + total, &n) != 1)
        return false;
    total += n;
    if (static_cast<size_t>(total) != plain.size() ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, TAG_SIZE,
                            output.data() + header + total) != 1)
        return false;
    output.resize(header + total + TAG_SIZE);
    return true;
}

bool parseHeader(const Bytes& input, Bytes& descriptor, size_t& header)
{
    if (input.size() < PREFIX + TAG_SIZE ||
        !std::equal(MAGIC.begin(), MAGIC.end(), input.begin()))
        return false;
    uint32_t dlen = 0;
    for (size_t i = 4; i < 8; ++i)
        dlen = (dlen << 8) | input[i];
    if (!dlen || dlen > MAX_DESCRIPTOR)
        return false;
    header = PREFIX + dlen;
    if (input.size() < header + TAG_SIZE ||
        input.size() - header - TAG_SIZE > MAX_PLAINTEXT)
        return false;
    descriptor.assign(input.begin() + PREFIX, input.begin() + header);
    return true;
}

bool decrypt(const Key& key, const Bytes& input, size_t header, std::string& plain)
{
    const size_t len = input.size() - header - TAG_SIZE;
    Bytes scratch(len + EVP_MAX_BLOCK_LENGTH);
    Wipe wipe{scratch.data(), scratch.size()};
    Cipher ctx(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
    int n = 0, total = 0, aad = 0;
    if (!ctx ||
        EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) != 1 ||
        EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, NONCE_SIZE, nullptr) != 1 ||
        EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), input.data() + 8) != 1 ||
        EVP_DecryptUpdate(ctx.get(), nullptr, &aad, input.data(), static_cast<int>(header)) != 1 ||
        EVP_DecryptUpdate(ctx.get(), scratch.data(), &n, input.data() + header,
                          static_cast<int>(len)) != 1)
        return false;
    total = n;
    if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, TAG_SIZE,
                           const_cast<unsigned char*>(input.data() + input.size() - TAG_SIZE)) != 1 ||
        EVP_DecryptFinal_ex(ctx.get(), scratch.data() + total, &n) != 1)
        return false;
    total += n;
    if (static_cast<size_t>(total) != len)
        return false;
    // Never pass unauthenticated plaintext to the LLSD parser.
    plain.assign(reinterpret_cast<const char*>(scratch.data()), len);
    return true;
}

bool readFile(const std::filesystem::path& path, Bytes& bytes)
{
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) return false;
    const auto end = stream.tellg();
    if (end < 0 || static_cast<uintmax_t>(end) > MAX_FILE)
        return false;
    bytes.resize(static_cast<size_t>(end));
    stream.seekg(0);
    return static_cast<bool>(stream.read(reinterpret_cast<char*>(bytes.data()),
                                         static_cast<std::streamsize>(bytes.size())));
}

std::string hex(const unsigned char* bytes, size_t size)
{
    const char* alphabet = "0123456789abcdef";
    std::string result(size * 2, '0');
    for (size_t i = 0; i < size; ++i)
    {
        result[i * 2] = alphabet[bytes[i] >> 4];
        result[i * 2 + 1] = alphabet[bytes[i] & 15];
    }
    return result;
}

bool writeAtomic(const std::filesystem::path& path, const Bytes& bytes)
{
    std::array<unsigned char, 16> random{};
    if (RAND_bytes(random.data(), static_cast<int>(random.size())) != 1) return false;
    auto tmp = path;
    tmp += ".tmp-" + hex(random.data(), random.size());

#if defined(_WIN32)
    HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
              written == bytes.size() && FlushFileBuffers(file);
    if (!CloseHandle(file)) ok = false;
    if (ok)
        ok = MoveFileExW(tmp.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
#else
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool ok = true;
    size_t offset = 0;
    while (offset < bytes.size())
    {
        const ssize_t n = ::write(fd, bytes.data() + offset, bytes.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ok = false; break; }
        offset += static_cast<size_t>(n);
    }
    if (ok && fsync(fd) != 0) ok = false;
    if (::close(fd) != 0) ok = false;
    if (ok) ok = ::rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) { ::unlink(tmp.c_str()); return false; }
    // Best-effort directory durability after the atomic replacement.
    auto parent = path.parent_path();
    if (parent.empty()) parent = ".";
    const int dir = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) { (void)fsync(dir); (void)::close(dir); }
    return true;
#endif
}

#if defined(_WIN32)
class DPAPIStore final : public KeyStore
{
public:
    bool protect(const Key& key, Bytes& descriptor) override
    {
        DATA_BLOB in{static_cast<DWORD>(key.size()), const_cast<BYTE*>(key.data())};
        DATA_BLOB out{};
        if (!CryptProtectData(&in, L"Holoneon Viewer credential vault key", nullptr,
                              nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
            return false;
        bool ok = out.pbData && out.cbData && out.cbData <= MAX_DESCRIPTOR;
        if (ok) descriptor.assign(out.pbData, out.pbData + out.cbData);
        LocalFree(out.pbData);
        return ok;
    }

    bool unprotect(const Bytes& descriptor, Key& key) override
    {
        DATA_BLOB in{static_cast<DWORD>(descriptor.size()), const_cast<BYTE*>(descriptor.data())};
        DATA_BLOB out{};
        if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                                CRYPTPROTECT_UI_FORBIDDEN, &out))
            return false;
        bool ok = out.pbData && out.cbData == key.size();
        if (ok) std::copy_n(out.pbData, key.size(), key.begin());
        if (out.pbData)
        {
            OPENSSL_cleanse(out.pbData, out.cbData);
            LocalFree(out.pbData);
        }
        return ok;
    }
};
#elif defined(__linux__) && defined(HOLONEON_HAVE_LIBSECRET_HEADERS)

// Use the actual libsecret headers for the ABI, but load the library at
// runtime so installations without libsecret can still launch the viewer.
struct SecretApi
{
    void* handle = dlopen("libsecret-1.so.0", RTLD_NOW | RTLD_LOCAL);
    template<typename T> T sym(const char* name) {
        return handle ? reinterpret_cast<T>(dlsym(handle, name)) : nullptr;
    }
    decltype(&secret_password_lookup_sync) lookup =
        sym<decltype(&secret_password_lookup_sync)>("secret_password_lookup_sync");
    decltype(&secret_password_store_sync) store =
        sym<decltype(&secret_password_store_sync)>("secret_password_store_sync");
    decltype(&secret_password_free) free_password =
        sym<decltype(&secret_password_free)>("secret_password_free");
    decltype(&g_error_free) free_error =
        sym<decltype(&g_error_free)>("g_error_free");
    decltype(&g_cancellable_new) new_cancel =
        sym<decltype(&g_cancellable_new)>("g_cancellable_new");
    decltype(&g_cancellable_cancel) cancel =
        sym<decltype(&g_cancellable_cancel)>("g_cancellable_cancel");
    decltype(&g_object_unref) unref =
        sym<decltype(&g_object_unref)>("g_object_unref");
    bool ready() const {
        return lookup && store && free_password && free_error &&
               new_cancel && cancel && unref;
    }
    // Keep libsecret loaded for process lifetime; its GLib types may be registered.
};

SecretApi& secretApi() { static SecretApi api; return api; }

const SecretSchema& schema()
{
    static const SecretSchema value = []{
        SecretSchema s{};
        s.name = "com.holoneon.Viewer.CredentialVault";
        s.flags = SECRET_SCHEMA_NONE;
        s.attributes[0].name = "vault";
        s.attributes[0].type = SECRET_SCHEMA_ATTRIBUTE_STRING;
        return s;
    }();
    return value;
}

// Libsecret's synchronous API can prompt to unlock a keyring. Bound the
// operation by requesting cancellation after ten seconds; never fall back
// to a file containing an unprotected key.
struct Deadline
{
    SecretApi& api;
    GCancellable* token;
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    std::thread watchdog;
    explicit Deadline(SecretApi& a) : api(a), token(api.new_cancel())
    {
        if (!token) return;
        try
        {
            watchdog = std::thread([this] {
                std::unique_lock<std::mutex> l(mutex);
                if (!cv.wait_for(l, std::chrono::seconds(10), [this]{return done;}))
                {
                    l.unlock();
                    api.cancel(token);
                }
            });
        }
        catch (...)
        {
            api.unref(token);
            token = nullptr;
        }
    }
    ~Deadline()
    {
        { std::lock_guard<std::mutex> l(mutex); done = true; }
        cv.notify_one();
        if (watchdog.joinable()) watchdog.join();
        if (token) api.unref(token);
    }
};

int unhex(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

class SecretStore final : public KeyStore
{
public:
    bool protect(const Key& key, Bytes& descriptor) override
    {
        auto& api = secretApi();
        if (!api.ready()) return false;
        // Unique identifier per new vault, so another installation or profile
        // cannot overwrite this key. Only the identifier is stored on disk.
        Bytes id(16);
        if (RAND_bytes(id.data(), static_cast<int>(id.size())) != 1) return false;
        const std::string id_text = hex(id.data(), id.size());
        std::string secret = hex(key.data(), key.size());
        Wipe wipe{secret.data(), secret.size()};
        Deadline deadline(api);
        if (!deadline.token) return false;
        GError* error = nullptr;
        const bool ok = api.store(&schema(), SECRET_COLLECTION_DEFAULT,
                                  "Holoneon Viewer credential vault key",
                                  secret.c_str(), deadline.token, &error,
                                  "vault", id_text.c_str(), nullptr);
        if (error) { api.free_error(error); return false; }
        if (!ok) return false;
        descriptor = std::move(id);
        return true;
    }

    bool unprotect(const Bytes& descriptor, Key& key) override
    {
        auto& api = secretApi();
        if (!api.ready() || descriptor.size() != 16) return false;
        const auto id = hex(descriptor.data(), descriptor.size());
        Deadline deadline(api);
        if (!deadline.token) return false;
        GError* error = nullptr;
        char* secret = api.lookup(&schema(), deadline.token, &error,
                                  "vault", id.c_str(), nullptr);
        bool ok = !error && secret && std::strlen(secret) == key.size() * 2;
        if (ok)
        {
            for (size_t i = 0; i < key.size(); ++i)
            {
                int hi = unhex(secret[2 * i]), lo = unhex(secret[2 * i + 1]);
                if (hi < 0 || lo < 0) { ok = false; break; }
                key[i] = static_cast<unsigned char>((hi << 4) | lo);
            }
        }
        if (secret)
        {
            OPENSSL_cleanse(secret, std::strlen(secret));
            api.free_password(secret);
        }
        if (error) api.free_error(error);
        return ok;
    }
};
#endif
} // namespace

struct Vault::Lock
{
#if defined(_WIN32)
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit Lock(const std::filesystem::path& path)
    {
        handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    bool valid() const { return handle != INVALID_HANDLE_VALUE; }
    ~Lock() { if (valid()) CloseHandle(handle); }
#else
    int fd = -1;
    explicit Lock(const std::filesystem::path& path)
    {
        fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0)
        { ::close(fd); fd = -1; }
    }
    bool valid() const { return fd >= 0; }
    ~Lock() { if (valid()) ::close(fd); }
#endif
};

std::shared_ptr<KeyStore> platformKeyStore()
{
#if defined(_WIN32)
    return std::make_shared<DPAPIStore>();
#elif defined(__linux__) && defined(HOLONEON_HAVE_LIBSECRET_HEADERS)
    if (secretApi().ready()) return std::make_shared<SecretStore>();
    return {};
#else
    // No weaker machine-derived fallback on unsupported systems.
    return {};
#endif
}

Vault::Vault(std::shared_ptr<KeyStore> backend)
    : mBackend(backend ? std::move(backend) : platformKeyStore())
{}

bool Vault::reset(const std::filesystem::path& path)
{
    auto lock_path = path;
    lock_path += ".lock";
    Lock lock(lock_path);
    if (!lock.valid()) return false;
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return !ec;
}

Vault::~Vault() { OPENSSL_cleanse(mKey.data(), mKey.size()); }

void Vault::disable()
{
    mWritable = false;
    OPENSSL_cleanse(mKey.data(), mKey.size());
    mDescriptor.clear();
}

bool Vault::fail(const char* message)
{
    mError = message;
    disable();
    return false;
}

bool Vault::open(const std::filesystem::path& path, std::string& plaintext)
{
    plaintext.clear();
    if (mLock) return fail("Credential vault was already opened.");
    if (!mBackend) return fail("Operating system credential store is unavailable.");
    mPath = path;
    auto lock_path = path;
    lock_path += ".lock";
    mLock = std::make_unique<Lock>(lock_path);
    if (!mLock->valid())
        return fail("Credential vault is already in use or its lock cannot be opened.");
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    // symlink_status can set ENOENT for a genuinely absent file.
    if (ec && ec != std::errc::no_such_file_or_directory)
        return fail("Cannot inspect the credential vault.");
    if (status.type() == std::filesystem::file_type::not_found)
    {
        mWritable = true;
        plaintext.clear();
        return true;
    }
    if (ec || !std::filesystem::is_regular_file(status))
        return fail("Credential vault is not a regular file.");
    Bytes bytes;
    size_t header = 0;
    if (!readFile(path, bytes) || !parseHeader(bytes, mDescriptor, header))
        return fail("Credential vault is invalid or unreadable.");
    if (!mBackend->unprotect(mDescriptor, mKey))
        return fail("Cannot unlock the operating system credential key.");
    if (!decrypt(mKey, bytes, header, plaintext))
        return fail("Credential vault authentication failed.");
    mWritable = true;
    return true;
}

bool Vault::save(const std::string& plain)
{
    if (!mWritable) return false;
    if (plain.size() > MAX_PLAINTEXT)
        return fail("Credential vault exceeds its size limit.");
    if (mDescriptor.empty())
    {
        if (RAND_priv_bytes(mKey.data(), static_cast<int>(mKey.size())) != 1 ||
            !mBackend->protect(mKey, mDescriptor))
            return fail("Cannot protect the credential key using the operating system.");
    }
    Bytes bytes;
    if (!encrypt(mKey, mDescriptor, plain, bytes))
        return fail("Could not encrypt the credential vault.");
    if (!writeAtomic(mPath, bytes))
        return fail("Could not safely replace the credential vault.");
    return true;
}
} // namespace HoloneonVault
