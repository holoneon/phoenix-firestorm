// Build separately with holoneonvault.cpp. No desktop keyring or viewer needed.
// This backend is test-only and never linked into the viewer.
#include "../holoneonvault.h"
#include <cassert>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <openssl/rand.h>

using namespace HoloneonVault;
namespace fs = std::filesystem;

class MockStore final : public KeyStore
{
public:
    bool available = true;
    Key stored{};
    bool protect(const Key& key, Bytes& id) override
    {
        if (!available) return false;
        stored = key;
        id = {7, 0, 3};
        return true;
    }
    bool unprotect(const Bytes& id, Key& key) override
    {
        if (!available || id != Bytes{7, 0, 3}) return false;
        key = stored;
        return true;
    }
};

static Bytes read(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}
static void write(const fs::path& p, const Bytes& b)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(b.data()), b.size());
    if (!out) throw std::runtime_error("test fixture write failed");
}
static void check(bool result, const char* text)
{
    if (!result) throw std::runtime_error(text);
}

int main()
{
    unsigned char random[8]{};
    check(RAND_bytes(random, sizeof random) == 1, "RNG");
    std::string suffix;
    for (auto byte : random) suffix += "0123456789abcdef"[byte >> 4], suffix += "0123456789abcdef"[byte & 15];
    auto dir = fs::temp_directory_path() / ("holoneon-vault-test-" + suffix);
    check(fs::create_directory(dir), "temporary directory");
    struct Cleanup { fs::path dir; ~Cleanup() { std::error_code ec; fs::remove_all(dir, ec); } } cleanup{dir};
    const auto p = dir / "vault";
    auto keys = std::make_shared<MockStore>();
    const std::string credentials = "<llsd>reusable-test-credential</llsd>";
    Bytes valid;
    {
        Vault v(keys);
        std::string plain;
        check(v.open(p, plain) && plain.empty(), "new vault");
        check(v.save(credentials), "write");
        auto first = read(p);
        check(v.save(credentials), "rewrite");
        valid = read(p);
        check(first != valid, "unique nonce/ciphertext");
        check(!std::equal(first.begin() + 8, first.begin() + 20, valid.begin() + 8), "unique nonce");
        check(std::search(valid.begin(), valid.end(), credentials.begin(), credentials.end()) == valid.end(), "no plaintext");
        Vault other(keys);
        check(!other.open(p, plain), "exclusive writer");
        check(!other.save("replace"), "second instance cannot overwrite");
        check(!Vault::reset(p), "reset must respect active writer");
        check(read(p) == valid, "exclusive writer preserves data");
    }
    {
        Vault v(keys);
        std::string plain;
        check(v.open(p, plain) && plain == credentials, "round trip");
    }
    // Modify the header, ciphertext and tag independently.
    for (size_t index : {size_t(0), size_t(9), size_t(20), size_t(23), valid.size()-1})
    {
        auto corrupt = valid;
        corrupt[index] ^= 1;
        write(p, corrupt);
        Vault v(keys);
        std::string plain;
        check(!v.open(p, plain), "reject tampered data");
        check(plain.empty(), "no unauthenticated plaintext");
        check(!v.save("replacement"), "no overwrite after bad tag/header");
        check(read(p) == corrupt, "corrupt original preserved");
    }
    write(p, valid);
    {
        auto wrong = std::make_shared<MockStore>();
        wrong->stored = keys->stored;
        wrong->stored[0] ^= 1;
        Vault v(wrong);
        std::string plain;
        check(!v.open(p, plain), "wrong key must fail");
        check(!v.save("replace") && read(p) == valid, "wrong key preserves vault");
    }
    {
        keys->available = false;
        Vault v(keys);
        std::string plain;
        check(!v.open(p, plain), "unavailable keyring must fail read");
        check(!v.save("replace") && read(p) == valid, "unavailable keyring preserves vault");
    }
    {
        const auto absent = dir / "new";
        Vault v(keys);
        std::string plain;
        check(v.open(absent, plain), "no prior vault");
        check(!v.save(credentials) && !fs::exists(absent), "no fallback without keyring");
    }
    {
        keys->available = true;
        auto bad = valid;
        bad.resize(11);
        write(p, bad);
        Vault v(keys);
        std::string plain;
        check(!v.open(p, plain) && !v.save("replace"), "truncated vault");
        check(read(p) == bad, "truncated vault preserved");
    }
    check(Vault::reset(p) && !fs::exists(p), "explicit reset removes vault");
    check(Vault::reset(p), "reset is idempotent");
    std::cout << "Holoneon credential vault: all standalone tests passed\n";
}
